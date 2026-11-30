"""Preserve local-file buffering and recover I2S writes in ESP32-audioI2S 4.0.1."""

from pathlib import Path

Import("env")

audio_dir = Path(env.subst("$PROJECT_LIBDEPS_DIR/$PIOENV")) / "ESP32-audioI2S/src"


def patch(filename, replacements):
    path = audio_dir / filename
    original = path.read_bytes()
    newline = b"\r\n" if b"\r\n" in original else b"\n"
    source = original
    for before, after in replacements:
        before = before.encode().replace(b"\n", newline)
        after = after.encode().replace(b"\n", newline)
        if source.count(after) == 1:
            continue
        if source.count(before) != 1:
            raise RuntimeError(f"Unexpected audio buffering code in {path}")
        source = source.replace(before, after, 1)
    if source != original:
        path.write_bytes(source)


patch("Audio.h", (
    (
        "    std::atomic<uint32_t> m_dmaFreeDesc = 0;",
        """    std::atomic<uint32_t> m_dmaFreeDesc = 0;
    std::atomic<uint32_t> m_dmaBacklogRecoveries = 0;""",
    ),
))

patch("Audio.cpp", (
    (
        "        if (m_dmaFreeDesc.load(std::memory_order_acquire) > settings.DMA_DESC_NUM) m_dmaFreeDesc = 0; // empty run",
        """        if (m_dmaFreeDesc.load(std::memory_order_acquire) > settings.DMA_DESC_NUM) {
            // The driver retains up to dma_desc_num - 1 completed buffers.
            // Refill those immediately after a stall rather than discarding all credits.
            m_dmaFreeDesc.store(settings.DMA_DESC_NUM - 1, std::memory_order_release);
            m_dmaBacklogRecoveries.fetch_add(1, std::memory_order_relaxed);
        }""",
    ),
    (
        """                if (!m_audioDataSize) m_audioDataSize = m_audioFileSize;
            }
            return;
        } else {
            m_f_stream = true;
            info(*this, evt_info, "stream ready");""",
        """                if (!m_audioDataSize) m_audioDataSize = m_audioFileSize;
                m_prlf.ctime = millis();
            }
            return;
        } else {
            // ALAC uses this WAV path with decoded PCM as input.
            // Give file reads and decoding a larger reserve at startup.
            constexpr size_t localPrefillBytes = 128 * 1024;
            if ((m_codec == CODEC_FLAC || m_codec == CODEC_WAV) &&
                m_audioFilePosition < m_audioFileSize && InBuff.bufferFilled() < localPrefillBytes &&
                millis() - m_prlf.ctime < 500) return;
            m_f_stream = true;
            info(*this, evt_info, "stream ready");""",
    ),
))
