#include "afe_audio_engine.h"

#include <nvs.h>
#include <algorithm>

#include <cassert>
#include <cstring>
#include <string_view>
#include <vector>

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <esp_vadn_models.h>

#include "audio_service.h"
#include "settings.h"
#include "wake_words/custom_wake_word.h"
#ifdef CONFIG_BILINGUAL_WAKE_WORD
#include "wake_words/korean_wake_word.h"
#endif

#define TAG "AfeAudioEngine"

#if CONFIG_USE_AUDIO_PROCESSOR
static constexpr bool kUseAfeForVoiceProcessing = true;
#else
static constexpr bool kUseAfeForVoiceProcessing = false;
#endif

AfeAudioEngine::AfeAudioEngine() { event_group_ = xEventGroupCreate(); }

AfeAudioEngine::~AfeAudioEngine() {
    custom_wake_word_.reset();
    if (afe_data_ != nullptr) {
        afe_iface_->destroy(afe_data_);
    }
    if (processing_task_stack_ != nullptr) {
        heap_caps_free(processing_task_stack_);
    }
    if (processing_task_buffer_ != nullptr) {
        heap_caps_free(processing_task_buffer_);
    }
    if (wake_word_encode_task_stack_ != nullptr) {
        heap_caps_free(wake_word_encode_task_stack_);
    }
    if (wake_word_encode_task_buffer_ != nullptr) {
        heap_caps_free(wake_word_encode_task_buffer_);
    }
    if (owns_models_ && models_ != nullptr) {
        esp_srmodel_deinit(models_);
    }
    if (event_group_ != nullptr) {
        vEventGroupDelete(event_group_);
    }
}

bool AfeAudioEngine::Initialize(AudioCodec* codec, int frame_duration_ms,
                                srmodel_list_t* models_list) {
    if (afe_data_ != nullptr || (codec_ != nullptr && !kUseAfeForVoiceProcessing &&
                                 wake_detector_ == WakeDetector::kNone)) {
        return true;
    }
    if (codec == nullptr) {
        ESP_LOGE(TAG, "Codec is null");
        return false;
    }

    codec_ = codec;
    frame_samples_ = frame_duration_ms * 16000 / 1000;
    output_buffer_.reserve(frame_samples_);

    if (models_list == nullptr) {
        models_ = esp_srmodel_init("model");
        owns_models_ = models_ != nullptr;
    } else {
        models_ = models_list;
    }

    char* wakenet_model_name = nullptr;
    char* multinet_model_name = nullptr;
    if (models_ != nullptr && models_->num > 0) {
        wakenet_model_name = esp_srmodel_filter(models_, ESP_WN_PREFIX, nullptr);
        multinet_model_name = esp_srmodel_filter(models_, ESP_MN_PREFIX, nullptr);
        for (int i = 0; i < models_->num; ++i) {
            ESP_LOGI(TAG, "Model %d: %s", i, models_->model_name[i]);
        }
    }

#if CONFIG_WEB_RUNTIME_WAKE_WORD
    web_custom_available_ = wakenet_model_name != nullptr &&
                            esp_srmodel_filter(models_, ESP_MN_PREFIX, "cn") != nullptr;
#endif
    if (multinet_model_name != nullptr && !web_custom_available_) {
        wake_detector_ = WakeDetector::kMultiNet;
        custom_wake_word_ = std::make_unique<CustomWakeWord>();
        custom_wake_word_->OnWakeWordDetected([this](const std::string& wake_word) {
            NotifyWakeWordDetected(wake_word);
        });
        if (!custom_wake_word_->Initialize(codec_, models_)) {
            ESP_LOGE(TAG, "Failed to initialize MultiNet wake-word detector");
            custom_wake_word_.reset();
            wake_detector_ = WakeDetector::kNone;
            return false;
        }
    } else if (wakenet_model_name != nullptr) {
        wake_detector_ = WakeDetector::kWakeNet;
#if CONFIG_SEND_WAKE_WORD_DATA
        if (!wake_word_audio_cache_.Initialize(16000 * 2)) {
            ESP_LOGW(TAG, "Wake-word audio upload disabled: PSRAM cache allocation failed");
        }
#endif
    }

    if (web_custom_available_) {
        Settings settings("wake_word");
        const std::string saved = settings.GetString("custom");
        const auto separator = saved.find('\n', 2);
        if (saved.size() > 2 && saved[1] == '\n' && separator != std::string::npos) {
            saved_word_ = saved.substr(2, separator - 2);
            saved_pinyin_ = saved.substr(separator + 1);
            if (saved[0] == '1') {
                custom_enabled_ = SetWebWakeCommand(saved_word_, saved_pinyin_);
            }
        }
    }

    const bool needs_afe = kUseAfeForVoiceProcessing || wake_detector_ != WakeDetector::kNone;
    if (!needs_afe) {
        ESP_LOGI(TAG, "Initialized as raw engine because AFE features are disabled");
        return true;
    }

    int ref_num = codec_->input_reference() ? 1 : 0;
    std::string input_format;
    for (int i = 0; i < codec_->input_channels() - ref_num; ++i) {
        input_format.push_back('M');
    }
    for (int i = 0; i < ref_num; ++i) {
        input_format.push_back('R');
    }

    char* vad_model_name =
        models_ == nullptr ? nullptr : esp_srmodel_filter(models_, ESP_VADN_PREFIX, nullptr);
    afe_config_t* afe_config =
        afe_config_init(input_format.c_str(), models_, AFE_TYPE_FD, AFE_MODE_LOW_COST);
    if (afe_config == nullptr) {
        ESP_LOGE(TAG, "Failed to create AFE configuration");
        return false;
    }

    afe_config->aec_init = codec_->input_reference();
    afe_config->aec_mode = AEC_MODE_FD_LOW_COST;
    afe_config->aec_nlp_level = AEC_NLP_LEVEL_VERYAGGR;
    afe_config->ns_init = false;
    afe_config->vad_init = kUseAfeForVoiceProcessing;
    afe_config->vad_mode = VAD_MODE_0;
    afe_config->vad_min_noise_ms = 100;
    if (vad_model_name != nullptr) {
        afe_config->vad_model_name = vad_model_name;
    }
    afe_config->wakenet_init = wake_detector_ == WakeDetector::kWakeNet;
    afe_config->wakenet_model_name = nullptr;
    afe_config->wakenet_model_name_2 = nullptr;
    if (wake_detector_ == WakeDetector::kWakeNet && models_ != nullptr) {
        std::vector<char*> wakenet_models;
        for (int i = 0; i < models_->num; ++i) {
            char* name = models_->model_name[i];
            if (name != nullptr && strncmp(name, ESP_WN_PREFIX, strlen(ESP_WN_PREFIX)) == 0) {
                wakenet_models.push_back(name);
            }
        }
        if (!wakenet_models.empty()) {
            afe_config->wakenet_model_name = wakenet_models[0];
        }
        if (wakenet_models.size() > 1) {
            afe_config->wakenet_model_name_2 = wakenet_models[1];
        }
        // Only the two models selected above are active in the AFE.
        wake_words_.clear();
        for (auto name : {afe_config->wakenet_model_name, afe_config->wakenet_model_name_2}) {
            if (name == nullptr) {
                continue;
            }
            auto words = esp_srmodel_get_wake_words(models_, name);
            if (words == nullptr) {
                continue;
            }
            std::string_view remaining(words);
            while (!remaining.empty()) {
                const auto end = remaining.find(';');
                const auto word = remaining.substr(0, end);
                if (!word.empty()) {
                    wake_words_.emplace_back(word);
                }
                if (end == std::string_view::npos) {
                    break;
                }
                remaining.remove_prefix(end + 1);
            }
        }
    }
    afe_config->agc_init = false;
    afe_config->memory_alloc_mode = AFE_MEMORY_ALLOC_MORE_PSRAM;

    ESP_LOGI(TAG, "Before AFE create: free=%u min=%u largest=%u",
             heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
             heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    afe_iface_ = esp_afe_handle_from_config(afe_config);
    if (afe_iface_ != nullptr) {
        afe_data_ = afe_iface_->create_from_config(afe_config);
    }
    afe_config_free(afe_config);

    if (afe_iface_ == nullptr || afe_data_ == nullptr) {
        ESP_LOGE(TAG, "Failed to create FD AFE instance");
        afe_iface_ = nullptr;
        afe_data_ = nullptr;
        return false;
    }

    if (wake_detector_ == WakeDetector::kWakeNet) {
        afe_iface_->disable_wakenet(afe_data_);
    }
    if (codec_->input_reference()) {
        afe_iface_->disable_aec(afe_data_);
    }
    afe_iface_->print_pipeline(afe_data_);

    if (processing_task_stack_ == nullptr) {
        processing_task_stack_ = static_cast<StackType_t*>(
            heap_caps_malloc(kProcessingTaskStackSize, MALLOC_CAP_SPIRAM));
    }
    if (processing_task_buffer_ == nullptr) {
        processing_task_buffer_ =
            static_cast<StaticTask_t*>(heap_caps_malloc(sizeof(StaticTask_t), MALLOC_CAP_INTERNAL));
    }
    if (processing_task_stack_ == nullptr || processing_task_buffer_ == nullptr) {
        ESP_LOGE(TAG, "Failed to allocate AFE processing task memory");
        afe_iface_->destroy(afe_data_);
        afe_data_ = nullptr;
        afe_iface_ = nullptr;
        return false;
    }

    processing_task_ = xTaskCreateStatic(
        [](void* arg) {
            auto* engine = static_cast<AfeAudioEngine*>(arg);
            engine->ProcessingTask();
            vTaskDelete(nullptr);
        },
        "audio_afe", kProcessingTaskStackSize, this, 3, processing_task_stack_,
        processing_task_buffer_);
    if (processing_task_ == nullptr) {
        ESP_LOGE(TAG, "Failed to create AFE processing task, internal free=%u largest=%u",
                 heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
        afe_iface_->destroy(afe_data_);
        afe_data_ = nullptr;
        afe_iface_ = nullptr;
        return false;
    }

    const char* detector = wake_detector_ == WakeDetector::kWakeNet
                               ? "WakeNet"
                               : (wake_detector_ == WakeDetector::kMultiNet ? "MultiNet" : "none");
    ESP_LOGI(TAG, "Initialized FD AFE, detector: %s, NS: off, feed: %d, fetch: %d", detector,
             afe_iface_->get_feed_chunksize(afe_data_), afe_iface_->get_fetch_chunksize(afe_data_));
    ESP_LOGI(TAG, "After AFE create: free=%u min=%u largest=%u",
             heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
             heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
#ifdef CONFIG_BILINGUAL_WAKE_WORD
    auto korean = std::make_unique<KoreanWakeWord>();
    if (korean->Initialize()) {
        korean_wake_word_ = std::move(korean);
        const auto saved = Settings("wake_word").GetInt(
            "lang_mode", static_cast<int32_t>(WakeLanguageMode::Bilingual));
        if (saved >= static_cast<int32_t>(WakeLanguageMode::Chinese) &&
            saved <= static_cast<int32_t>(WakeLanguageMode::Bilingual)) {
            wake_language_ = static_cast<WakeLanguageMode>(saved);
        }
    } else {
        ESP_LOGE(TAG, "Korean wake-word model unavailable");
    }
#endif
    return true;
}

void AfeAudioEngine::Feed(std::vector<int16_t>&& data) {
    EventBits_t bits = xEventGroupGetBits(event_group_);
    if ((bits & kVoiceProcessingEnabled) && !kUseAfeForVoiceProcessing) {
        OutputRawAudio(data);
    }
    if (afe_data_ == nullptr || (bits & kAfeActive) == 0) {
        return;
    }

    std::lock_guard<std::mutex> lock(input_buffer_mutex_);
    if ((xEventGroupGetBits(event_group_) & kAfeActive) == 0) {
        return;
    }
    input_buffer_.insert(input_buffer_.end(), data.begin(), data.end());
    size_t chunk_size = afe_iface_->get_feed_chunksize(afe_data_) * codec_->input_channels();
    while (input_buffer_.size() >= chunk_size) {
        afe_iface_->feed(afe_data_, input_buffer_.data());
        input_buffer_.erase(input_buffer_.begin(), input_buffer_.begin() + chunk_size);
    }
}

void AfeAudioEngine::EnableWakeWordDetection(bool enable) {
    if (!HasWakeWord()) {
        return;
    }

    // WakeNet enable/disable on the AFE instance is applied by ProcessingTask
    // (see ApplyAfeControls), driven by the kWakeWordEnabled bit.
    if (enable) {
        if (wake_detector_ == WakeDetector::kMultiNet) {
            custom_wake_word_->Start();
        }
        xEventGroupSetBits(event_group_, kWakeWordEnabled);
    } else {
        xEventGroupClearBits(event_group_, kWakeWordEnabled);
        if (wake_detector_ == WakeDetector::kMultiNet) {
            custom_wake_word_->Stop();
        }
    }
    UpdateActiveState();
}

void AfeAudioEngine::EnableVoiceProcessing(bool enable) {
    if (enable) {
        xEventGroupSetBits(event_group_, kVoiceProcessingEnabled);
    } else {
        xEventGroupClearBits(event_group_, kVoiceProcessingEnabled);
        is_speaking_ = false;
    }
    UpdateActiveState();
}

void AfeAudioEngine::EnableDeviceAec(bool enable) {
    device_aec_enabled_.store(enable);
    if (enable && (codec_ == nullptr || !codec_->input_reference())) {
        ESP_LOGW(TAG, "Device AEC requires a playback reference channel");
    }
    UpdateAecState();
}

bool AfeAudioEngine::HasWakeWord() const { return wake_detector_ != WakeDetector::kNone; }

std::vector<std::string> AfeAudioEngine::GetWakeWords() const {
#ifdef CONFIG_BILINGUAL_WAKE_WORD
    const auto language = EffectiveWakeLanguage();
    if (language == WakeLanguageMode::Korean) {
        return {korean_wake_word_->CurrentWord()};
    }
#endif
    std::vector<std::string> words;
    if (web_custom_available_) {
        std::lock_guard<std::mutex> lock(wake_setup_mutex_);
        words = custom_enabled_ ? std::vector<std::string>{saved_word_} : wake_words_;
    } else {
        words = custom_wake_word_ ? custom_wake_word_->GetWakeWords() : wake_words_;
    }
#ifdef CONFIG_BILINGUAL_WAKE_WORD
    if (language == WakeLanguageMode::Bilingual) {
        words.push_back(korean_wake_word_->CurrentWord());
    }
#endif
    return words;
}

bool AfeAudioEngine::IsWakeWordDetectionEnabled() const {
    return event_group_ != nullptr && (xEventGroupGetBits(event_group_) & kWakeWordEnabled) != 0;
}

bool AfeAudioEngine::IsVoiceProcessingEnabled() const {
    return event_group_ != nullptr &&
           (xEventGroupGetBits(event_group_) & kVoiceProcessingEnabled) != 0;
}

size_t AfeAudioEngine::GetFeedSize() const {
    return afe_data_ == nullptr ? frame_samples_ : afe_iface_->get_feed_chunksize(afe_data_);
}

void AfeAudioEngine::OnWakeWordDetected(
    std::function<void(const std::string& wake_word)> callback) {
    wake_word_detected_callback_ = std::move(callback);
}

void AfeAudioEngine::OnOutput(std::function<void(std::vector<int16_t>&& data)> callback) {
    output_callback_ = std::move(callback);
}

void AfeAudioEngine::OnVadStateChange(std::function<void(bool speaking)> callback) {
    vad_state_change_callback_ = std::move(callback);
}

void AfeAudioEngine::UpdateActiveState() {
    EventBits_t bits = xEventGroupGetBits(event_group_);
#ifdef CONFIG_BILINGUAL_WAKE_WORD
    if ((bits & kWakeWordEnabled) == 0) {
        korean_reset_pending_ = true;
    }
#endif
    const bool afe_active =
        afe_data_ != nullptr && ((bits & kWakeWordEnabled) ||
                                 (kUseAfeForVoiceProcessing && (bits & kVoiceProcessingEnabled)));
    if (afe_active) {
        xEventGroupSetBits(event_group_, kAfeActive);
    } else {
        xEventGroupClearBits(event_group_, kAfeActive);
        control_generation_.fetch_add(1);
        std::lock_guard<std::mutex> lock(input_buffer_mutex_);
        input_buffer_.clear();
        if (afe_data_ != nullptr) {
            // Don't call reset_buffer() here: this runs in the main task while
            // ProcessingTask may be inside fetch_with_delay() on the same AFE
            // instance, and a concurrent reset corrupts the ring buffer state.
            // Defer the reset to ProcessingTask, which owns the fetch side.
            reset_pending_ = true;
        }
    }
    if ((bits & kVoiceProcessingEnabled) == 0) {
        // output_buffer_ is owned by the task that produces output frames,
        // so let that task clear it instead of racing with it here.
        output_reset_pending_ = true;
    }
    afe_control_dirty_ = true;
}

void AfeAudioEngine::UpdateAecState() {
    if (afe_data_ == nullptr || codec_ == nullptr || !codec_->input_reference()) {
        return;
    }
    afe_control_dirty_ = true;
}

void AfeAudioEngine::ApplyAfeControls() {
    EventBits_t bits = xEventGroupGetBits(event_group_);
    if (wake_detector_ == WakeDetector::kWakeNet) {
        std::lock_guard<std::mutex> lock(wake_setup_mutex_);
        bool chinese_allowed = true;
#ifdef CONFIG_BILINGUAL_WAKE_WORD
        chinese_allowed = EffectiveWakeLanguage() != WakeLanguageMode::Korean;
#endif
        if ((bits & kWakeWordEnabled) && chinese_allowed && !custom_enabled_ && wake_setup_.trial == 0) {
            afe_iface_->enable_wakenet(afe_data_);
        } else {
            afe_iface_->disable_wakenet(afe_data_);
        }
    }
    if (codec_->input_reference()) {
        const bool enable_aec = (bits & kWakeWordEnabled) ||
                                (device_aec_enabled_.load() && (bits & kVoiceProcessingEnabled));
        if (enable_aec) {
            afe_iface_->enable_aec(afe_data_);
        } else {
            afe_iface_->disable_aec(afe_data_);
        }
    }
}

void AfeAudioEngine::ApplyPendingReset() {
    if (!reset_pending_.exchange(false)) {
        return;
    }
    // Discard audio recorded before (re)activation. Holding input_buffer_mutex_
    // serializes the reset against Feed(); fetch/reset both run in this task.
    std::lock_guard<std::mutex> lock(input_buffer_mutex_);
    input_buffer_.clear();
    afe_iface_->reset_buffer(afe_data_);
}

void AfeAudioEngine::ProcessingTask() {
    while (true) {
        xEventGroupWaitBits(event_group_, kAfeActive, pdFALSE, pdTRUE, portMAX_DELAY);
        ApplyPendingReset();
        if ((xEventGroupGetBits(event_group_) & kAfeActive) == 0) {
            continue;
        }
        if (afe_control_dirty_.exchange(false)) {
            // WakeNet/AEC toggles are not safe against a concurrent fetch,
            // so they are applied here, in the task that owns the fetch side.
            ApplyAfeControls();
        }
        const uint32_t generation = control_generation_.load();
        auto* result = afe_iface_->fetch_with_delay(afe_data_, portMAX_DELAY);
        if (generation != control_generation_.load() ||
            (xEventGroupGetBits(event_group_) & kAfeActive) == 0) {
            // A disable/re-enable may make an old blocked fetch return after the
            // AFE is active again. Reset immediately and never process that frame.
            ApplyPendingReset();
            continue;
        }
        if (result == nullptr || result->ret_value == ESP_FAIL) {
            if (result != nullptr) {
                ESP_LOGW(TAG, "AFE fetch failed: %d", result->ret_value);
            }
            continue;
        }

        EventBits_t bits = xEventGroupGetBits(event_group_);
        if (bits & kWakeWordEnabled) {
            HandleWakeWordResult(result, generation);
        }
        if (kUseAfeForVoiceProcessing && (bits & kVoiceProcessingEnabled)) {
            HandleVoiceResult(result);
        }
    }
}

void AfeAudioEngine::HandleWakeWordResult(const afe_fetch_result_t* result, uint32_t generation) {
    if (wake_detector_ == WakeDetector::kMultiNet) {
        custom_wake_word_->FeedMono(result->data, result->data_size / sizeof(int16_t));
        return;
    }
#ifdef CONFIG_BILINGUAL_WAKE_WORD
    if (EffectiveWakeLanguage() == WakeLanguageMode::Korean ||
        (korean_wake_word_ && korean_wake_word_->TrialActive())) {
#if CONFIG_SEND_WAKE_WORD_DATA
        wake_word_audio_cache_.Store(result->data, result->data_size / sizeof(int16_t));
#endif
        FeedKoreanWakeWord(result->data, result->data_size / sizeof(int16_t), generation);
        return;
    }
#endif

    if (web_custom_available_) {
        std::lock_guard<std::mutex> lock(wake_setup_mutex_);
        if (generation != control_generation_.load()) {
            return;
        }
        UpdateWakeTrial(esp_timer_get_time());
        if (wake_setup_.trial != 0 || custom_enabled_) {
#if CONFIG_SEND_WAKE_WORD_DATA
            if (wake_setup_.trial == 0) {
                wake_word_audio_cache_.Store(result->data, result->data_size / sizeof(int16_t));
            }
#endif
            if (wake_setup_.trial == 0 || wake_setup_.listening) {
                custom_wake_word_->Start();
                custom_wake_word_->FeedMono(result->data, result->data_size / sizeof(int16_t));
            }
#ifdef CONFIG_BILINGUAL_WAKE_WORD
            if (wake_setup_.trial == 0) {
                FeedKoreanWakeWord(result->data, result->data_size / sizeof(int16_t), generation);
            }
#endif
            return;
        }
    }
#if CONFIG_SEND_WAKE_WORD_DATA
    wake_word_audio_cache_.Store(result->data, result->data_size / sizeof(int16_t));
#endif
    if (result->wakeup_state != WAKENET_DETECTED) {
#ifdef CONFIG_BILINGUAL_WAKE_WORD
        FeedKoreanWakeWord(result->data, result->data_size / sizeof(int16_t), generation);
#endif
        return;
    }

    int model_index = result->wakenet_model_index - 1;
    if (model_index < 0 || model_index >= static_cast<int>(wake_words_.size())) {
        ESP_LOGE(TAG, "Invalid WakeNet model index: %d", result->wakenet_model_index);
        return;
    }

    NotifyWakeWordDetected(wake_words_[model_index]);
}

#ifdef CONFIG_BILINGUAL_WAKE_WORD
WakeLanguageMode AfeAudioEngine::EffectiveWakeLanguage() const {
    return korean_wake_word_ && korean_wake_word_->Ready()
               ? wake_language_.load()
               : WakeLanguageMode::Chinese;
}

void AfeAudioEngine::FeedKoreanWakeWord(const int16_t* pcm, size_t samples, uint32_t generation) {
    if (EffectiveWakeLanguage() == WakeLanguageMode::Chinese || !IsWakeWordDetectionEnabled() ||
        generation != control_generation_.load()) {
        return;
    }
    if (korean_reset_pending_.exchange(false)) {
        korean_wake_word_->Reset();
    }
    const auto detected = korean_wake_word_->Feed({pcm, samples});
    if (!detected.empty() && generation == control_generation_.load()) {
        NotifyWakeWordDetected(detected);
    }
}

const char* AfeAudioEngine::ConfigureKoreanWake(std::string_view name, std::span<const uint8_t> model, bool custom) {
    if (!korean_wake_word_ || !korean_wake_word_->Ready()) {
        return "韩语模型还未就绪。";
    }
    const char* error = korean_wake_word_->Configure(name, model, custom);
    if (error == nullptr) {
        InvalidateWakeAudio();
    }
    return error;
}

bool AfeAudioEngine::StartKoreanWakeTrial(std::span<const uint8_t> model) {
    std::lock_guard lock(wake_setup_mutex_);
    return EffectiveWakeLanguage() != WakeLanguageMode::Chinese && wake_setup_.trial == 0 &&
           IsWakeWordDetectionEnabled() && korean_wake_word_->StartTrial(model);
}

bool AfeAudioEngine::StartKoreanWakeCapture() {
    std::lock_guard lock(wake_setup_mutex_);
    return EffectiveWakeLanguage() != WakeLanguageMode::Chinese && wake_setup_.trial == 0 &&
           IsWakeWordDetectionEnabled() && korean_wake_word_->StartCapture();
}

bool AfeAudioEngine::ReadKoreanWakeSample(std::span<uint8_t> sample) const {
    return korean_wake_word_ && korean_wake_word_->ReadSample(sample);
}

void AfeAudioEngine::ClearKoreanWakeTrial() {
    if (korean_wake_word_) {
        korean_wake_word_->ClearTrial();
    }
}

KoreanWakeTrialResult AfeAudioEngine::GetKoreanWakeTrialResult() const {
    return korean_wake_word_ ? korean_wake_word_->GetTrialResult() : KoreanWakeTrialResult::None;
}
#endif

void AfeAudioEngine::NotifyWakeWordDetected(const std::string& word) {
    if ((xEventGroupClearBits(event_group_, kWakeWordEnabled) & kWakeWordEnabled) == 0) {
        return;
    }
    last_detected_wake_word_ = word;
    // UpdateActiveState marks the AFE controls dirty; the next loop iteration
    // of ProcessingTask disables WakeNet via ApplyAfeControls.
    UpdateActiveState();
    if (wake_word_detected_callback_) {
        wake_word_detected_callback_(last_detected_wake_word_);
    }
}

namespace {
bool ValidChineseWakeWord(const std::string& word, const std::string& pinyin) {
    if (word.size() < 6 || word.size() > 24 || word.size() % 3 != 0 || pinyin.empty() ||
        pinyin.size() > 63) {
        return false;
    }
    for (size_t i = 0; i < word.size(); i += 3) {
        const auto a = static_cast<unsigned char>(word[i]);
        const auto b = static_cast<unsigned char>(word[i + 1]);
        const auto c = static_cast<unsigned char>(word[i + 2]);
        const auto codepoint = ((a & 15) << 12) | ((b & 63) << 6) | (c & 63);
        if ((a & 0xf0) != 0xe0 || (b & 0xc0) != 0x80 || (c & 0xc0) != 0x80 || codepoint < 0x4e00 ||
            codepoint > 0x9fff) {
            return false;
        }
    }
    size_t syllables = 1;
    bool has_letter = false;
    for (char ch : pinyin) {
        if (ch >= 'a' && ch <= 'z') {
            has_letter = true;
        } else if (ch == ' ' && has_letter) {
            ++syllables;
            has_letter = false;
        } else {
            return false;
        }
    }
    return has_letter && syllables == word.size() / 3;
}

bool PersistWakeWord(const std::string& value) {
    nvs_handle_t handle;
    if (nvs_open("wake_word", NVS_READWRITE, &handle) != ESP_OK) {
        return false;
    }
    auto ret = nvs_set_str(handle, "custom", value.c_str());
    if (ret == ESP_OK) {
        ret = nvs_commit(handle);
    }
    nvs_close(handle);
    return ret == ESP_OK;
}
}  // namespace

bool AfeAudioEngine::SetWebWakeCommand(const std::string& word, const std::string& pinyin) {
    if (!ValidChineseWakeWord(word, pinyin)) {
        return false;
    }
    if (custom_wake_word_) {
        return custom_wake_word_->SetCommand(pinyin, word);
    }
    auto detector = std::make_unique<CustomWakeWord>();
    if (!detector->Initialize(codec_, models_, pinyin, word)) {
        return false;
    }
    detector->OnWakeWordDetected([this](const std::string& detected) {
        if (wake_setup_.trial != 0) {
            if (wake_setup_.listening) {
                wake_setup_.results[trial_attempt_++] = 1;
                wake_setup_.listening = false;
            }
            return;
        }
        NotifyWakeWordDetected(detected);
    });
    custom_wake_word_ = std::move(detector);
    return true;
}

void AfeAudioEngine::InvalidateWakeAudio() {
    wake_word_audio_cache_.Clear();
    ++control_generation_;
    afe_control_dirty_ = true;
    reset_pending_ = true;
#ifdef CONFIG_BILINGUAL_WAKE_WORD
    korean_reset_pending_ = true;
#endif
}

void AfeAudioEngine::CancelWakeTrial() {
    wake_setup_ = {};
    draft_word_.clear();
    draft_pinyin_.clear();
    if (custom_enabled_ && !SetWebWakeCommand(saved_word_, saved_pinyin_)) {
        ESP_LOGE(TAG, "Could not restore saved MultiNet phrase; using WakeNet");
        custom_enabled_ = false;
    }
    InvalidateWakeAudio();
}

void AfeAudioEngine::UpdateWakeTrial(int64_t now) {
    if (wake_setup_.trial == 0) {
        return;
    }
    if (now >= trial_deadline_) {
        CancelWakeTrial();
    } else if (wake_setup_.listening && now >= attempt_deadline_) {
        wake_setup_.results[trial_attempt_++] = -1;
        wake_setup_.listening = false;
        custom_wake_word_->Stop();
    }
}

WakeSetupStatus AfeAudioEngine::ConfigureWakeWord(WakeSetupAction action, uint32_t trial,
                                                  const std::string& word,
                                                  const std::string& pinyin) {
    if (!web_custom_available_) {
        return {};
    }
    std::lock_guard<std::mutex> lock(wake_setup_mutex_);
    const int64_t now = esp_timer_get_time();
    UpdateWakeTrial(now);
    const char* error = nullptr;
    bool chinese_allowed = true;
#ifdef CONFIG_BILINGUAL_WAKE_WORD
    chinese_allowed = EffectiveWakeLanguage() != WakeLanguageMode::Korean;
#endif
    if (action == WakeSetupAction::SetLanguage) {
#ifdef CONFIG_BILINGUAL_WAKE_WORD
        if (korean_wake_word_ && korean_wake_word_->GetTrialResult() == KoreanWakeTrialResult::Listening) {
            error = "请等韩语试说结束后再切换唤醒模式。";
        }
        auto language = WakeLanguageMode::Chinese;
        if (word == "korean") {
            language = WakeLanguageMode::Korean;
        } else if (word == "bilingual") {
            language = WakeLanguageMode::Bilingual;
        } else if (word != "chinese") {
            error = "未知的唤醒模式。";
        }
        if (!error && language != WakeLanguageMode::Chinese &&
            (!korean_wake_word_ || !korean_wake_word_->Ready())) {
            error = "韩语唤醒模型还未就绪。";
        }
        if (!error && language != wake_language_.load()) {
            nvs_handle_t handle;
            auto result = nvs_open("wake_word", NVS_READWRITE, &handle);
            if (result == ESP_OK) {
                result = nvs_set_i32(handle, "lang_mode", static_cast<int32_t>(language));
                if (result == ESP_OK) {
                    result = nvs_commit(handle);
                }
                nvs_close(handle);
            }
            if (result == ESP_OK) {
                wake_language_ = language;
                if (wake_setup_.trial != 0) {
                    CancelWakeTrial();
                } else {
                    InvalidateWakeAudio();
                }
            } else {
                error = "无法保存唤醒模式。";
            }
        }
#else
        error = "当前固件没有韩语唤醒模型。";
#endif
    } else if (action == WakeSetupAction::Start) {
        if (!chinese_allowed) {
            error = "请先切换到中文或中韩同时，再试说中文词。";
        } else if (!SetWebWakeCommand(word, pinyin)) {
            error = "请输入 2–8 个汉字和对应拼音，或检查语音模型。";
        } else {
            wake_setup_ = {};
            if (++next_trial_ == 0) {
                ++next_trial_;
            }
            wake_setup_.trial = next_trial_;
            draft_word_ = word;
            draft_pinyin_ = pinyin;
            trial_attempt_ = 0;
            trial_deadline_ = now + 120'000'000;
            InvalidateWakeAudio();
        }
    } else if (action == WakeSetupAction::Default) {
        if (!PersistWakeWord("0\n" + saved_word_ + "\n" + saved_pinyin_)) {
            error = "无法保存唤醒配置。";
        } else {
            custom_enabled_ = false;
            CancelWakeTrial();
        }
    } else if (action == WakeSetupAction::Custom) {
        if (wake_setup_.trial != 0 || saved_word_.empty() ||
            !SetWebWakeCommand(saved_word_, saved_pinyin_)) {
            error = "无法启用已保存的词，请重新试说。";
        } else if (!PersistWakeWord("1\n" + saved_word_ + "\n" + saved_pinyin_)) {
            error = "无法保存唤醒配置。";
        } else {
            custom_enabled_ = true;
            InvalidateWakeAudio();
        }
    } else if (action != WakeSetupAction::Status) {
        if (trial == 0 || trial != wake_setup_.trial) {
            error = "试说已过期，请重新开始。";
        } else if (action == WakeSetupAction::Cancel) {
            CancelWakeTrial();
        } else if (action == WakeSetupAction::Listen) {
            if (wake_setup_.listening || trial_attempt_ == wake_setup_.results.size()) {
                error = "当前无法开始下一次试说。";
            } else if (!custom_wake_word_->SetCommand(draft_pinyin_, draft_word_)) {
                error = "无法启用试说。";
            } else {
                wake_setup_.listening = true;
                attempt_deadline_ = now + 5'000'000;
                InvalidateWakeAudio();
            }
        } else if (action == WakeSetupAction::Save) {
            if (trial_attempt_ != wake_setup_.results.size() ||
                std::find(wake_setup_.results.begin(), wake_setup_.results.end(), 1) ==
                    wake_setup_.results.end()) {
                error = "请完成三次试说，且至少识别成功一次。";
            } else if (!PersistWakeWord("1\n" + draft_word_ + "\n" + draft_pinyin_)) {
                error = "无法保存唤醒配置。";
            } else {
                custom_enabled_ = true;
                saved_word_ = draft_word_;
                saved_pinyin_ = std::move(draft_pinyin_);
                draft_word_.clear();
                wake_setup_ = {};
                InvalidateWakeAudio();
            }
        }
    }
    auto status = wake_setup_;
    status.available = true;
#ifdef CONFIG_BILINGUAL_WAKE_WORD
    status.korean_available = korean_wake_word_ && korean_wake_word_->Ready();
    status.language_mode = EffectiveWakeLanguage();
    if (status.korean_available) {
        status.korean_word = korean_wake_word_->CurrentWord();
    }
#endif
    status.custom_enabled = custom_enabled_;
    status.saved_word = saved_word_;
    status.saved_pinyin = saved_pinyin_;
    status.error = error;
    return status;
}

void AfeAudioEngine::HandleVoiceResult(const afe_fetch_result_t* result) {
    if (output_reset_pending_.exchange(false)) {
        output_buffer_.clear();
    }
    if (vad_state_change_callback_) {
        if (result->vad_state == VAD_SPEECH && !is_speaking_) {
            is_speaking_ = true;
            vad_state_change_callback_(true);
        } else if (result->vad_state == VAD_SILENCE && is_speaking_) {
            is_speaking_ = false;
            vad_state_change_callback_(false);
        }
    }
    if (!output_callback_) {
        return;
    }

    size_t samples = result->data_size / sizeof(int16_t);
    output_buffer_.insert(output_buffer_.end(), result->data, result->data + samples);
    while (output_buffer_.size() >= static_cast<size_t>(frame_samples_)) {
        if (output_buffer_.size() == static_cast<size_t>(frame_samples_)) {
            output_callback_(std::move(output_buffer_));
            output_buffer_.clear();
            output_buffer_.reserve(frame_samples_);
        } else {
            output_callback_(std::vector<int16_t>(output_buffer_.begin(),
                                                  output_buffer_.begin() + frame_samples_));
            output_buffer_.erase(output_buffer_.begin(), output_buffer_.begin() + frame_samples_);
        }
    }
}

void AfeAudioEngine::OutputRawAudio(const std::vector<int16_t>& data) {
    if (!output_callback_ || codec_ == nullptr) {
        return;
    }
    if (output_reset_pending_.exchange(false)) {
        output_buffer_.clear();
    }
    const size_t channels = codec_->input_channels();
    if (channels <= 1) {
        output_buffer_.insert(output_buffer_.end(), data.begin(), data.end());
    } else {
        for (size_t i = 0; i < data.size(); i += channels) {
            output_buffer_.push_back(data[i]);
        }
    }
    while (output_buffer_.size() >= static_cast<size_t>(frame_samples_)) {
        output_callback_(
            std::vector<int16_t>(output_buffer_.begin(), output_buffer_.begin() + frame_samples_));
        output_buffer_.erase(output_buffer_.begin(), output_buffer_.begin() + frame_samples_);
    }
}

void AfeAudioEngine::EncodeWakeWordData() {
    if (wake_detector_ == WakeDetector::kMultiNet) {
        custom_wake_word_->EncodeWakeWordData();
        return;
    }
    if (wake_detector_ != WakeDetector::kWakeNet) {
        return;
    }

    const size_t stack_size = 4096 * 6;
    wake_word_opus_.clear();
    if (wake_word_encode_task_stack_ == nullptr) {
        wake_word_encode_task_stack_ =
            static_cast<StackType_t*>(heap_caps_malloc(stack_size, MALLOC_CAP_SPIRAM));
        assert(wake_word_encode_task_stack_ != nullptr);
    }
    if (wake_word_encode_task_buffer_ == nullptr) {
        wake_word_encode_task_buffer_ =
            static_cast<StaticTask_t*>(heap_caps_malloc(sizeof(StaticTask_t), MALLOC_CAP_INTERNAL));
        assert(wake_word_encode_task_buffer_ != nullptr);
    }

    wake_word_encode_task_ = xTaskCreateStatic(
        [](void* arg) {
            auto* engine = static_cast<AfeAudioEngine*>(arg);
            auto start_time = esp_timer_get_time();
            esp_opus_enc_config_t opus_enc_cfg = AS_OPUS_ENC_CONFIG();
            void* encoder_handle = nullptr;
            auto ret =
                esp_opus_enc_open(&opus_enc_cfg, sizeof(esp_opus_enc_config_t), &encoder_handle);
            if (encoder_handle == nullptr) {
                ESP_LOGE(TAG, "Failed to create wake-word encoder: %d", ret);
                engine->wake_word_audio_cache_.Clear();
                {
                    std::lock_guard<std::mutex> lock(engine->wake_word_mutex_);
                    engine->wake_word_opus_.emplace_back();
                    engine->wake_word_cv_.notify_all();
                }
                vTaskDelete(nullptr);
                return;
            }

            int frame_size = 0;
            int outbuf_size = 0;
            esp_opus_enc_get_frame_size(encoder_handle, &frame_size, &outbuf_size);
            frame_size /= sizeof(int16_t);
            int packets = 0;
            std::vector<int16_t> input(frame_size);
            esp_audio_enc_in_frame_t in = {};
            esp_audio_enc_out_frame_t out = {};

            const size_t cached_samples = engine->wake_word_audio_cache_.Size();
            for (size_t offset = 0; offset + static_cast<size_t>(frame_size) <= cached_samples;
                 offset += frame_size) {
                if (engine->wake_word_audio_cache_.Read(offset, input.data(), frame_size) !=
                    static_cast<size_t>(frame_size)) {
                    break;
                }
                std::vector<uint8_t> opus_buf(outbuf_size);
                in.buffer = reinterpret_cast<uint8_t*>(input.data());
                in.len = frame_size * sizeof(int16_t);
                out.buffer = opus_buf.data();
                out.len = outbuf_size;
                out.encoded_bytes = 0;
                ret = esp_opus_enc_process(encoder_handle, &in, &out);
                if (ret == ESP_AUDIO_ERR_OK) {
                    std::lock_guard<std::mutex> lock(engine->wake_word_mutex_);
                    engine->wake_word_opus_.emplace_back(opus_buf.data(),
                                                         opus_buf.data() + out.encoded_bytes);
                    engine->wake_word_cv_.notify_all();
                    ++packets;
                } else {
                    ESP_LOGE(TAG, "Failed to encode wake-word audio: %d", ret);
                }
            }

            engine->wake_word_audio_cache_.Clear();
            esp_opus_enc_close(encoder_handle);
            ESP_LOGI(TAG, "Encoded wake word into %d packets in %ld ms", packets,
                     static_cast<long>((esp_timer_get_time() - start_time) / 1000));
            {
                std::lock_guard<std::mutex> lock(engine->wake_word_mutex_);
                engine->wake_word_opus_.emplace_back();
                engine->wake_word_cv_.notify_all();
            }
            vTaskDelete(nullptr);
        },
        "encode_wake_word", stack_size, this, 2, wake_word_encode_task_stack_,
        wake_word_encode_task_buffer_);
}

bool AfeAudioEngine::GetWakeWordOpus(std::vector<uint8_t>& opus) {
    if (wake_detector_ == WakeDetector::kMultiNet) {
        return custom_wake_word_->GetWakeWordOpus(opus);
    }
    if (wake_detector_ != WakeDetector::kWakeNet) {
        return false;
    }
    std::unique_lock<std::mutex> lock(wake_word_mutex_);
    wake_word_cv_.wait(lock, [this]() { return !wake_word_opus_.empty(); });
    opus.swap(wake_word_opus_.front());
    wake_word_opus_.pop_front();
    return !opus.empty();
}
