"""Experimental Korean wake-word template generation for a CPU-only host."""

import argparse
import asyncio
from array import array
import json
import math
from pathlib import Path
import re
import statistics
import subprocess
import sys
import unicodedata


VOICES = ("ko-KR-SunHiNeural", "ko-KR-InJoonNeural")
FRAMES = 24
BANDS = 20
FRAME_BYTES = 320
MAGIC = b"KWT2"
TEMPLATES = 6


def validate_name(name):
    value = unicodedata.normalize("NFC", name).strip()
    if not re.fullmatch(r"[가-힣]{2,8}(?: [가-힣]{2,8})?", value):
        raise ValueError("请输入 2–8 个韩文字，可包含一个词间空格。")
    if len(value.replace(" ", "")) > 8:
        raise ValueError("唤醒名称最多 8 个韩文字。")
    return value


async def synthesize(phrase, voice, rate, pitch, capacity):
    import edge_tts
    from edge_tts.exceptions import EdgeTTSException

    async with capacity:
        for attempt in range(3):
            try:
                return await fetch_sample(edge_tts, phrase, voice, rate, pitch)
            except (EdgeTTSException, OSError, asyncio.TimeoutError):
                if attempt == 2:
                    raise
                await asyncio.sleep(attempt + 1)


async def fetch_sample(edge_tts, phrase, voice, rate, pitch):
    audio = await fetch_tts_audio(edge_tts, phrase, voice, rate, pitch)
    return await asyncio.to_thread(decode, audio)


async def fetch_tts_audio(edge_tts, phrase, voice, rate, pitch):
    request = edge_tts.Communicate(phrase, voice, rate=rate, pitch=pitch, connect_timeout=8, receive_timeout=10)
    data = bytearray()
    async with asyncio.timeout(20):
        async for packet in request.stream():
            if packet["type"] == "audio":
                data.extend(packet["data"])
                if len(data) > 128 * 1024:
                    raise ValueError("Unexpectedly large TTS sample")
    if not data:
        raise ValueError("TTS did not return audio")
    return bytes(data)


async def preview_audio(name):
    import edge_tts
    from edge_tts.exceptions import EdgeTTSException

    try:
        async with asyncio.timeout(8):
            return await fetch_tts_audio(edge_tts, validate_name(name), VOICES[0], "+0%", "+0Hz")
    except EdgeTTSException as error:
        raise OSError("Korean preview audio unavailable") from error


def decode(audio):
    result = subprocess.run(
        ["ffmpeg", "-nostdin", "-hide_banner", "-loglevel", "error", "-i", "pipe:0",
         "-t", "4", "-ac", "1", "-ar", "16000", "-f", "s16le", "pipe:1"],
        input=audio, capture_output=True, check=True, timeout=15,
    )
    return result.stdout


def normalized(values):
    bands = [(values[i] + values[i + 1]) / 2 for i in range(0, 40, 2)]
    mean = statistics.fmean(bands)
    scale = math.sqrt(statistics.fmean((value - mean) ** 2 for value in bands))
    if scale <= 1e-6:
        return bytes([128] * BANDS)
    return bytes(max(0, min(255, round(128 + (value - mean) * 42 / scale))) for value in bands)


def encode_features(pcm):
    from pymicro_features import MicroFrontend

    frames = [pcm[offset:offset + FRAME_BYTES] for offset in range(0, len(pcm) - FRAME_BYTES + 1, FRAME_BYTES)]
    energy = [math.sqrt(statistics.fmean(value * value for value in array("h", frame))) for frame in frames]
    if not energy or max(energy) < 100:
        raise ValueError("TTS sample is too quiet")
    cutoff = max(60, max(energy) * 0.08)
    active = [index for index, value in enumerate(energy) if value >= cutoff]
    if not active:
        raise ValueError("TTS sample contained no speech")

    start = max(0, active[0] - 2)
    end = min(len(frames), active[-1] + 3)
    frontend = MicroFrontend()
    features = []
    for frame in frames[start:end]:
        result = frontend.process_samples(frame)
        if len(result.features) == 40:
            features.append(normalized(result.features))
    if len(features) < 16:
        raise ValueError("Sample is too short for template generation")
    return b"".join(features[round(i * (len(features) - 1) / (FRAMES - 1))] for i in range(FRAMES))


def distance(left, right):
    """Banded DTW on uniformly sampled, per-frame normalized mel features."""
    infinite = 1 << 30
    previous = [0] + [infinite] * FRAMES
    for i in range(FRAMES):
        current = [infinite] * (FRAMES + 1)
        first = left[i * BANDS:(i + 1) * BANDS]
        for j in range(max(0, i - 4), min(FRAMES, i + 5)):
            second = right[j * BANDS:(j + 1) * BANDS]
            cost = sum(abs(x - y) for x, y in zip(first, second))
            current[j + 1] = cost + min(previous[j], previous[j + 1], current[j])
        previous = current
    return round(previous[-1] / (FRAMES * BANDS))


async def generate(name):
    name = validate_name(name)
    phrase = name
    capacity = asyncio.Semaphore(2)
    last = ord(phrase[-1]) - ord("가")
    vowel = last // 28 % 21
    similar = phrase[:-1] + chr(ord("가") + last + (28 if vowel < 20 else -28))
    negative_phrases = tuple(dict.fromkeys(
        text for text in ("안녕", "오늘 날씨가 어때", "오픈클로", "안녕하세요", similar,
                          "보라" if phrase == "보리" else "보리", "도리") if text != phrase
    ))
    train = [(phrase, voice, rate, "+0Hz") for voice in VOICES for rate in ("-12%", "+0%", "+12%")]
    positive = [(phrase, voice, rate, pitch) for voice in VOICES
                for rate, pitch in (("-6%", "-12Hz"), ("+6%", "+12Hz"))]
    negative = [(word, VOICES[index % len(VOICES)], "+0%", "+0Hz")
                for index, word in enumerate(negative_phrases)]
    async with asyncio.timeout(100):
        clips = await asyncio.gather(*(synthesize(*item, capacity) for item in train + positive + negative))
    features = [encode_features(clip) for clip in clips]
    templates = features[:len(train)]
    held_out = features[len(train):len(train) + len(positive)]
    distractors = features[len(train) + len(positive):]
    positive_scores = [min(distance(probe, model) for model in templates) for probe in held_out]
    negative_scores = [min(distance(probe, model) for model in templates) for probe in distractors]
    lower, upper = max(positive_scores), min(negative_scores)
    metrics = {"held_out_positive": positive_scores, "near_negative": negative_scores}
    # Close variants may reduce sensitivity. Keep every measured negative above the
    # threshold, and leave final acceptance to the user's trial on their own device.
    cutoff = min(40, upper - 1, lower + 1)
    passed = sum(score <= cutoff for score in positive_scores)
    if cutoff <= 0 or passed * 2 < len(positive_scores):
        raise ValueError(f"No reliable validation margin: {metrics}")
    packet = MAGIC + bytes((TEMPLATES, FRAMES, BANDS, cutoff)) + b"".join(templates)
    return phrase, packet, {**metrics, "cutoff": cutoff, "held_out_matches": passed}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("name")
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    try:
        phrase, model, report = asyncio.run(generate(args.name))
        args.output.write_bytes(model)
        print(json.dumps({"phrase": phrase, "bytes": len(model), **report}, ensure_ascii=False))
    except (OSError, ValueError, TimeoutError, subprocess.CalledProcessError) as error:
        sys.exit(str(error))
