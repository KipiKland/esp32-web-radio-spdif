"""Adapt buffering and report I2S clock configuration in ESP32-audioI2S 4.0.1."""

from pathlib import Path

Import("env")

audio_dir = Path(env.subst("$PROJECT_LIBDEPS_DIR/$PIOENV")) / "ESP32-audioI2S/src"


def patch(filename, replacements):
    path = audio_dir / filename
    original = path.read_bytes()
    newline = b"\r\n" if b"\r\n" in original else b"\n"
    source = original
    for before, after in replacements:
        after = after.encode().replace(b"\n", newline)
        if source.count(after) == 1:
            continue
        variants = (before,) if isinstance(before, str) else before
        for variant in variants:
            previous = variant.encode().replace(b"\n", newline)
            if source.count(previous) == 1:
                source = source.replace(previous, after, 1)
                break
        else:
            raise RuntimeError(f"Unexpected audio buffering code in {path}: {variants[0][:100]!r}")
    if source != original:
        path.write_bytes(source)


patch("Audio.h", (
    (
        "    void             setOutputSampleRate(OutputSR_t sr);",
        "    void             setOutputSampleRate(OutputSR_t sr, uint32_t sourceRate = 0);",
    ),
    (
        (
            "    std::atomic<uint32_t> m_dmaFreeDesc = 0;\n    std::atomic<uint32_t> m_dmaBacklogRecoveries = 0;",
            "    std::atomic<uint32_t> m_dmaFreeDesc = 0;",
        ),
        """    std::atomic<uint32_t> m_dmaFreeDesc = 0;
    std::atomic<uint32_t> m_dmaBacklogRecoveries = 0;
    std::atomic<uint32_t> m_lastI2sOutputRate = 0;
    std::atomic<esp_err_t> m_lastI2sClockResult = ESP_OK;
    std::atomic<esp_err_t> m_lastI2sEnableResult = ESP_OK;""",
    ),
))

legacy_clock_configuration = """    // With 32-bit stereo slots, 192 kHz needs 12.288 MHz BCLK.
    // Use 24.576 MHz MCLK instead of requesting 49.152 MHz at the WM8805 input.
    const auto outputRate = m_i2s_std_cfg.clk_cfg.sample_rate_hz;
    m_i2s_std_cfg.clk_cfg.mclk_multiple =
        outputRate == 192000 ? I2S_MCLK_MULTIPLE_128 : I2S_MCLK_MULTIPLE_256;
    const esp_err_t clockResult =
        i2s_channel_reconfig_std_clock(m_i2s_tx_handle, &m_i2s_std_cfg.clk_cfg);
"""

event_diagnostics = """    const esp_err_t enableResult = i2s_channel_enable(m_i2s_tx_handle);
    if (outputRate == 192000 || clockResult != ESP_OK || enableResult != ESP_OK) {
        info(*this, evt_info, "[I2S clock] {} Hz, {}x MCLK, configure={}, enable={}",
             outputRate, static_cast<unsigned>(m_i2s_std_cfg.clk_cfg.mclk_multiple),
             esp_err_to_name(clockResult), esp_err_to_name(enableResult));
    }"""

clock_results = """    const esp_err_t enableResult = i2s_channel_enable(m_i2s_tx_handle);
    m_lastI2sClockResult.store(clockResult, std::memory_order_relaxed);
    m_lastI2sEnableResult.store(enableResult, std::memory_order_relaxed);
    m_lastI2sOutputRate.store(outputRate, std::memory_order_release);"""

patch("Audio.cpp", (
    (
        "void Audio::setOutputSampleRate(OutputSR_t sr) { //",
        "void Audio::setOutputSampleRate(OutputSR_t sr, uint32_t sourceRate) { //",
    ),
    (
        """        m_output_sr = SR_ORIGIN; // output sr is source sr
    }
    reconfigI2S();""",
        """        m_output_sr = SR_ORIGIN; // output sr is source sr
        // Local lossless files can supply their rate before the decoder runs.
        // Avoid enabling the previous track's clock during the transition.
        if (sourceRate && sourceRate != m_i2s_items.sampleRate) {
            setSampleRate(sourceRate);
            return;
        }
    }
    reconfigI2S();""",
    ),
    (
        (
            """    i2s_channel_reconfig_std_clock(m_i2s_tx_handle, &m_i2s_std_cfg.clk_cfg);
    i2s_channel_enable(m_i2s_tx_handle);""",
            legacy_clock_configuration + """    if (clockResult != ESP_OK) {
        AUDIO_LOG_ERROR("I2S clock reconfiguration failed at {} Hz: {}",
                        outputRate, esp_err_to_name(clockResult));
    } else if (outputRate == 192000) {
        AUDIO_LOG_INFO("I2S output configured for 192000 Hz with 128x MCLK");
    }
    i2s_channel_enable(m_i2s_tx_handle);""",
            legacy_clock_configuration + event_diagnostics,
            legacy_clock_configuration + clock_results,
        ),
        """    const auto outputRate = m_i2s_std_cfg.clk_cfg.sample_rate_hz;
    m_i2s_std_cfg.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
    const esp_err_t clockResult =
        i2s_channel_reconfig_std_clock(m_i2s_tx_handle, &m_i2s_std_cfg.clk_cfg);
""" + clock_results,
    ),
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
        ("""                if (!m_audioDataSize) m_audioDataSize = m_audioFileSize;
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
            info(*this, evt_info, "stream ready");"""),
        """                if (!m_audioDataSize) m_audioDataSize = m_audioFileSize;
                m_prlf.ctime = millis();
            }
            return;
        } else {
            // Includes virtual WAV (ALAC). Short files can start at EOF.
            prefillTarget = PlaybackBuffer::localTarget(getBitRate(), getSampleRate(), m_codec == CODEC_FLAC);
            if (!m_f_allDataReceived && m_audioFilePosition < m_audioFileSize &&
                InBuff.bufferFilled() < prefillTarget && millis() - m_prlf.ctime < 500) return;
            m_f_stream = true;
            info(*this, evt_info, "stream ready");""",
    ),
))

# Use the existing PSRAM ring buffer as a reserve for live HTTP(S) streams.
patch("audiolib_structs.hpp", (
    (
        "struct pwst_t { // used in processWebStream\n    uint16_t maxFrameSize;",
        """struct pwst_t { // used in processWebStream
    uint32_t prefillStartedAt = 0;
    uint16_t maxFrameSize;""",
    ),
))

patch("Audio.cpp", (
    (
        "        m_pwst.chunkSize = 0;\n        m_metacount = m_metaint;",
        """        m_pwst.chunkSize = 0;
        m_pwst.prefillStartedAt = millis();
        m_metacount = m_metaint;""",
    ),
    (
        ("    m_pwst.availableBytes = m_client->available(); // available from stream\n    // chunked data tramsfer",
         """    m_pwst.availableBytes = m_client->available(); // available from stream
    constexpr uint32_t radioPrefillTimeoutMs = 4000;
    const bool prefillExpired = millis() - m_pwst.prefillStartedAt >= radioPrefillTimeoutMs;
    if (!m_f_allDataReceived && (m_f_stream || (!m_f_tts && prefillExpired))) {
        streamDetection(m_pwst.availableBytes);
        if (m_dataMode != AUDIO_DATA) return;
    }
    // chunked data tramsfer"""),
        """    m_pwst.availableBytes = m_client->available(); // available from stream
    const uint32_t nowMs = millis();
    const bool prefillExpired = PlaybackBuffer::radioDeadline(nowMs - m_pwst.prefillStartedAt,
        nowMs - radioAttemptAt, !radioRecovery && !m_m3uTrial && waitingForRadioPcm.load(std::memory_order_relaxed));
    if (!m_f_allDataReceived && (m_f_stream || (!m_f_tts && prefillExpired))) {
        streamDetection(m_pwst.availableBytes);
        if (m_dataMode != AUDIO_DATA) return;
    }
    // chunked data tramsfer""",
    ),
    (
        "    if (m_f_stream) {\n        if (!m_f_allDataReceived) streamDetection(m_pwst.availableBytes);\n        if (!m_pwst.f_clientIsConnected) {",
        "    if (m_f_stream) {\n        if (!m_pwst.f_clientIsConnected) {",
    ),
    (
        ("    if (((InBuff.bufferFilled() > m_pwst.maxFrameSize) || (m_f_allDataReceived)) && !m_f_stream) { // waiting for buffer filled",
         """    constexpr size_t radioPrefillBytes = 64 * 1024;
    const size_t buffered = InBuff.bufferFilled();
    const bool hasReserve = m_f_tts || prefillExpired || !m_pwst.f_clientIsConnected ||
        buffered >= std::min(radioPrefillBytes, InBuff.getBufsize());
    if (!m_f_stream && ((m_decoder && buffered > m_pwst.maxFrameSize && hasReserve) || m_f_allDataReceived)) {"""),
        """    if (!m_f_stream && m_decoder)
        prefillTarget = PlaybackBuffer::radioTarget(icyBitrate ? icyBitrate : getBitRate(),
            m_pwst.maxFrameSize, unstableRadio, InBuff.getBufsize());
    const size_t buffered = InBuff.bufferFilled();
    const bool hasReserve = m_f_tts || prefillExpired || !m_pwst.f_clientIsConnected ||
        buffered >= prefillTarget;
    if (!m_f_stream && ((m_decoder && buffered > m_pwst.maxFrameSize && hasReserve) || m_f_allDataReceived)) {""",
    ),
))

# Try classic M3U alternatives until decoded audio reaches the I2S driver.
# HLS manifests keep the library's existing segment and variant handling.
patch("Audio.h", (
    (
        "    uint8_t          getBitsPerSample();",
        """    uint8_t          getBitsPerSample();
    bool             m3uTrialActive() const { return m_m3uTrial; }
    void             clearM3uTrial();""",
    ),
    (
        "    std::vector<ps_ptr<char>> m_playlistContent; // m3u8 playlist buffer from responseHeader",
        """    std::vector<ps_ptr<char>> m_playlistContent; // m3u8 playlist buffer from responseHeader
    std::deque<ps_ptr<char>> m_m3uAlternatives;
    std::atomic<bool> m_m3uWaitingForPcm{false};
    std::atomic<bool> m_m3uAttemptFailed{false};
    uint32_t m_m3uStartedAt = 0;
    bool m_m3uTrial = false;
    void beginM3uTrial();
    void tryNextM3uUrl();""",
    ),
))

classic_m3u_trial = """void Audio::clearM3uTrial() {
    m_m3uAlternatives.clear();
    m_m3uWaitingForPcm.store(false, std::memory_order_relaxed);
    m_m3uAttemptFailed.store(false, std::memory_order_relaxed);
    m_m3uTrial = false;
}

void Audio::tryNextM3uUrl() {
    if (m_m3uAlternatives.empty()) {
        stopSong();
        clearM3uTrial();
        return;
    }
    auto candidate = std::move(m_m3uAlternatives.front());
    m_m3uAlternatives.pop_front();
    // Start with fresh decoder, receive and transport state for each URL.
    const bool connected = connecttohost(candidate.c_get());
    m_m3uStartedAt = millis();
    m_m3uAttemptFailed.store(false, std::memory_order_relaxed);
    m_m3uWaitingForPcm.store(true, std::memory_order_relaxed);
    m_m3uTrial = true;
    if (!connected) stopSong();
}

void Audio::beginM3uTrial() {
    if (m_m3uTrial) {
        // A classic playlist inside a candidate can point back to itself.
        stopSong();
        return;
    }
    for (auto& line : m_playlistContent) {
        line.trim();
        if (line.starts_with_icase("http://") || line.starts_with_icase("https://")) {
            m_m3uAlternatives.emplace_back(std::move(line));
        }
    }
    tryNextM3uUrl();
}

void Audio::loop() {

    get_info();
    if (m_m3uTrial) {
        constexpr uint32_t lockTimeMs = 12000;
        if (!m_m3uWaitingForPcm.load(std::memory_order_acquire)) {
            clearM3uTrial();
        } else if (!m_f_running || m_m3uAttemptFailed.load(std::memory_order_acquire) ||
                   millis() - m_m3uStartedAt >= lockTimeMs) {
            tryNextM3uUrl();
            return;
        }
    }"""
traced_m3u_trial = (classic_m3u_trial
    .replace("    const bool connected = connecttohost(candidate.c_get());",
             """    if (m3uDiagnostic) m3uDiagnostic("Connecting", candidate.c_get());
    const bool connected = connecttohost(candidate.c_get());
    if (connected && m3uDiagnostic) m3uDiagnostic("Waiting for decoded audio", nullptr);""")
    .replace("            clearM3uTrial();",
             """            if (m3uDiagnostic) m3uDiagnostic("Audio locked", nullptr);
            clearM3uTrial();""")
    .replace("            tryNextM3uUrl();",
             """            if (m3uDiagnostic) {
                m3uDiagnostic(!m_f_running ? "Connection closed or rejected" :
                    m_m3uAttemptFailed.load(std::memory_order_relaxed) ? "Stream or decode error" :
                    "No audio within 12 seconds", nullptr);
            }
            tryNextM3uUrl();""")
)

progress_m3u_trial = (traced_m3u_trial
    .replace("    m_m3uStartedAt = millis();",
             """    m_m3uStartedAt = millis();
    m_m3uLastProgressAt = m_m3uStartedAt;
    m_m3uLastPosition = 0;
    m_m3uLastBuffered = 0;""")
    .replace("        constexpr uint32_t lockTimeMs = 12000;",
             """        const uint32_t now = millis();
        const auto buffered = InBuff.bufferFilled();
        if (m_dataMode == AUDIO_DATA &&
            (m_audioFilePosition > m_m3uLastPosition || buffered > m_m3uLastBuffered)) {
            m_m3uLastPosition = m_audioFilePosition;
            m_m3uLastBuffered = buffered;
            m_m3uLastProgressAt = now;
        }""")
    .replace("                   millis() - m_m3uStartedAt >= lockTimeMs) {",
             """                   now - m_m3uLastProgressAt >= 12000 ||
                   now - m_m3uStartedAt >= 60000) {""")
    .replace('"No audio within 12 seconds", nullptr);',
             """now - m_m3uStartedAt >= 60000 ? "No audio lock after 60 seconds" :
                    "No stream progress for 12 seconds", nullptr);""")
)

terminal_m3u_trial = (progress_m3u_trial
    .replace("    m_m3uTrial = false;",
             "    m_m3uTrial = false;\n    m3uExhausted = false;")
    .replace("""        stopSong();
        clearM3uTrial();
        return;""",
             """        stopSong();
        clearM3uTrial();
        m3uExhausted = true;
        return;""")
)

patch("Audio.cpp", (
    (
        "                if (m_playlistFormat == FORMAT_M3U) httpPrint(parsePlaylist_M3U().c_get());",
        "                if (m_playlistFormat == FORMAT_M3U) beginM3uTrial();",
    ),
    (
        "            if (bytesConsumed == 0) {",
        """            if (continueI2S && bytesConsumed &&
                m_m3uWaitingForPcm.load(std::memory_order_relaxed)) {
                m_m3uWaitingForPcm.store(false, std::memory_order_release);
            }

            if (bytesConsumed == 0) {""",
    ),
    (
        (progress_m3u_trial, traced_m3u_trial, classic_m3u_trial, "void Audio::loop() {\n\n    get_info();"),
        terminal_m3u_trial,
    ),
))

# A failed candidate should advance the trial instead of restarting the same
# URL through the library's usual web-stream or MP3 recovery path.
patch("Audio.cpp", (
    (
        "            connecttohost(m_lastHost.get());\n            return 0;",
        """            if (m_m3uWaitingForPcm.load(std::memory_order_relaxed)) {
                m_m3uAttemptFailed.store(true, std::memory_order_release);
            } else {
                connecttohost(m_lastHost.get());
            }
            return 0;""",
    ),
    (
        "        connecttohost(m_lastHost.get());\n\n        m_sdet.cnt_slow = 0;",
        """        if (m_m3uWaitingForPcm.load(std::memory_order_relaxed)) {
            m_m3uAttemptFailed.store(true, std::memory_order_release);
        } else {
            connecttohost(m_lastHost.get());
        }

        m_sdet.cnt_slow = 0;""",
    ),
))

patch("Audio.h", (
    (
        "    const char*      getCodecname() { return codecname[m_codec]; }",
        """    bool             enqueueM3uUrl(const char* url);
    bool             startM3uUrls();
    const char*      getCodecname() { return codecname[m_codec]; }""",
    ),
))

patch("Audio.cpp", (
    (
        "ps_ptr<char> Audio::parsePlaylist_M3U() {",
        """bool Audio::enqueueM3uUrl(const char* url) {
    ps_ptr<char> candidate = url;
    if (!candidate.valid()) return false;
    m_m3uAlternatives.emplace_back(std::move(candidate));
    return true;
}

bool Audio::startM3uUrls() {
    if (m_m3uAlternatives.empty()) return false;
    tryNextM3uUrl();
    return m_m3uTrial;
}

ps_ptr<char> Audio::parsePlaylist_M3U() {""",
    ),
))


patch("Audio.h", (
    (
        "    const char*      getCodecname() { return codecname[m_codec]; }",
        """    const char*      getCodecname() { return codecname[m_codec]; }
    void (*m3uDiagnostic)(const char* status, const char* attemptedUrl) = nullptr;""",
    ),
))


patch("Audio.h", (
    (
        "    void (*m3uDiagnostic)(const char* status, const char* attemptedUrl) = nullptr;",
        """    void (*m3uDiagnostic)(const char* status, const char* attemptedUrl) = nullptr;
    bool (*m3uDownload)(Audio&, const char* url) = nullptr;
    bool m3uDownloadAttempted = false;""",
    ),
    (
        "    void tryNextM3uUrl();",
        """    void tryNextM3uUrl();
    uint32_t m_m3uLastProgressAt = 0;
    uint32_t m_m3uLastPosition = 0;
    size_t m_m3uLastBuffered = 0;
    bool downloadDetectedM3u();""",
    ),
))

patch("Audio.cpp", (
    (
        "            case AUDIO_PLAYLISTINIT:\n                if (!readPlayListData()) stopSong();",
        """            case AUDIO_PLAYLISTINIT:
                if (downloadDetectedM3u()) break;
                if (!readPlayListData()) stopSong();""",
    ),
    (
        "            case AUDIO_PLAYLISTINIT:\n                if (readPlayListData())",
        """            case AUDIO_PLAYLISTINIT:
                if (downloadDetectedM3u()) break;
                if (readPlayListData())""",
    ),
    (
        "bool Audio::readPlayListData() {",
        """bool Audio::downloadDetectedM3u() {
    if (!m3uDownload || m3uDownloadAttempted || m_m3uTrial) return false;
    const bool ambiguousHls = m_playlistFormat == FORMAT_M3U8 &&
        m_expectedPlsFmt != FORMAT_M3U8 && (m_content_type == "application/x-mpegurl" ||
        m_content_type == "application/vnd.apple.mpegurl");
    if (m_playlistFormat != FORMAT_M3U && !ambiguousHls) return false;
    ps_ptr<char> url = m_currentHost;
    if (!url.valid()) return false;
    m3uDownloadAttempted = true;
    stopSong();
    m3uDownload(*this, url.c_get());
    return true;
}

bool Audio::readPlayListData() {""",
    ),
))

# Some download endpoints have no filename in the URL and return generic
# binary content. Use the attachment filename before choosing a decoder.
patch("Audio.h", (
    (
        "        ContentTypeSeen,\n        Redirect,",
        "        ContentTypeSeen,\n        ClassicM3uAttachment,\n        Redirect,",
    ),
))

m3u_attachment_filename = '''            const int nextParameter = fn.index_of(';');
            if (nextParameter >= 0) fn[nextParameter] = '\\0';
            fn.trim();
            if (fn.ends_with_icase(".m3u")) return HeaderResult::ClassicM3uAttachment;
            info(*this, evt_info, "Filename is {}", fn.get());'''

playlist_attachment_detection = """    if (classicM3uAttachment) {
        m_codec = CODEC_NONE;
        m_playlistFormat = FORMAT_M3U;
        ct_seen = true;
    }
    if (ct_seen) {
        goto lastToDo;"""

patch("Audio.cpp", (
    (
        (m3u_attachment_filename, '            info(*this, evt_info, "Filename is {}", fn.get());'),
        m3u_attachment_filename.replace('fn.ends_with_icase(".m3u")',
                                        '(fn.ends_with_icase(".m3u") || fn.ends_with_icase(".xspf"))'),
    ),
    (
        "    bool         ct_seen = false;\n    int          pos = 0;",
        """    bool         ct_seen = false;
    bool         classicM3uAttachment = false;
    int          pos = 0;""",
    ),
    (
        "            case HeaderResult::ContentTypeSeen: ct_seen = true; break;",
        """            case HeaderResult::ContentTypeSeen: ct_seen = true; break;
            case HeaderResult::ClassicM3uAttachment: classicM3uAttachment = true; break;""",
    ),
    (
        (playlist_attachment_detection, "    if (ct_seen) {\n        goto lastToDo;"),
        playlist_attachment_detection.replace("if (classicM3uAttachment)",
                                              "if (classicM3uAttachment && m_expectedPlsFmt != FORMAT_M3U8)"),
    ),
))

patch("Audio.cpp", (
    (
        '        {"audio/x-mpegurl", CT_M3U},',
        """        {"audio/x-mpegurl", CT_M3U},
        {"application/xspf+xml", CT_M3U},""",
    ),
))


# An HLS document can have an extensionless redirect and an M3U MIME type.
# Keep using its HLS decoder once the body has identified the format.
patch("Audio.h", (
    (
        "    bool m3uDownloadAttempted = false;",
        """    bool m3uDownloadAttempted = false;
    bool connectHlsPlaylist(const char* url);""",
    ),
))

patch("Audio.cpp", (
    (
        "bool Audio::httpPrint(const char* host) {",
        """bool Audio::connectHlsPlaylist(const char* url) {
    if (!connecttohost(url)) return false;
    m_expectedPlsFmt = FORMAT_M3U8;
    return true;
}

bool Audio::httpPrint(const char* host) {""",
    ),
    (
        '    if (ct_val == CT_M3U && ct == "audio/mpegurl" && m_expectedPlsFmt == FORMAT_M3U8) { ct_val = CT_M3U8; }',
        """    if (ct_val == CT_M3U && m_expectedPlsFmt == FORMAT_M3U8 &&
        (ct == "audio/mpegurl" || ct == "audio/x-mpegurl")) { ct_val = CT_M3U8; }""",
    ),
))

patch("Audio.h", (
    (
        "    void             clearM3uTrial();",
        """    void             clearM3uTrial();
    bool m3uExhausted = false;""",
    ),
))

# Reject local-file decoder rates before any PCM enters the output buffers.
patch("Audio.h", (
    (
        (
            """    bool connectHlsPlaylist(const char* url);
    uint32_t sdSampleRateLimit = 0;
    std::atomic<bool> sdSampleRateRejected = false;""",
            "    bool connectHlsPlaylist(const char* url);",
        ),
        """    bool connectHlsPlaylist(const char* url);
    uint32_t sdSampleRateLimit = 0;
    std::atomic<bool> sdSampleRateRejected = false;
    std::atomic<bool> sdPaused = false;""",
    ),
))

patch("Audio.cpp", (
    (
        "int Audio::sendBytes(uint8_t* data, size_t len) {",
        """int Audio::sendBytes(uint8_t* data, size_t len) {
    if (m_dataMode == AUDIO_LOCALFILE &&
        sdSampleRateRejected.load(std::memory_order_relaxed)) return 0;""",
    ),
    (
        """        m_sbyt.f_setDecodeParamsOnce = false;
        setDecoderItems();""",
        """        m_sbyt.f_setDecodeParamsOnce = false;
        if (m_dataMode == AUDIO_LOCALFILE && sdSampleRateLimit &&
            m_decoder->getSampleRate() > sdSampleRateLimit) {
            m_validSamples = 0;
            sdSampleRateRejected.store(true, std::memory_order_release);
            return 0;
        }
        setDecoderItems();""",
    ),
))

# Keep the SD decoder and its buffered PCM intact while the player is paused.
patch("Audio.cpp", (
    (
        "void Audio::playAudioData() {",
        """void Audio::playAudioData() {
    if (sdPaused.load(std::memory_order_acquire)) {
        vTaskDelay(1);
        return;
    }""",
    ),
))

# evt_eof also fires on header timeout. Only the drained local-file branch
# may advance the album. Publish the flag together with isRunning().
patch("Audio.h", (
    (("    std::atomic<bool> sdPaused = false;\n    bool sdDrained = false;\n    bool sdBuffered() const { return m_dataMode == AUDIO_LOCALFILE && m_f_allDataReceived; }",
      "    std::atomic<bool> sdPaused = false;\n    bool sdDrained = false;",
      "    std::atomic<bool> sdPaused = false;"),
     "    std::atomic<bool> sdPaused = false;\n    bool sdDrained = false;\n    bool sdBuffered() const { return m_dataMode == AUDIO_LOCALFILE && m_f_allDataReceived; }\n    uint8_t sdReadMisses = 0;"),
))
patch("Audio.cpp", (
    ("    exit:\n        ps_ptr<char> afn;",
     "        sdDrained = true;\n    exit:\n        ps_ptr<char> afn;"),
))

# Track short/failed local reads in the existing feed loop, without polling SPI.
patch("Audio.cpp", (
    ("    if (m_prlf.bytesAddedToBuffer > 0) { InBuff.bytesWritten(m_prlf.bytesAddedToBuffer); }",
     """    if (m_prlf.bytesAddedToBuffer > 0) { InBuff.bytesWritten(m_prlf.bytesAddedToBuffer); }
    if (m_prlf.bytesAddedToBuffer > 0 || m_audioFilePosition >= m_audioFileSize) sdReadMisses = 0;
    else if (m_prlf.availableBytes && sdReadMisses < 255) ++sdReadMisses;"""),
))

# Header timeout clears m_f_running before stopSong(). A dangling VFS file
# must never survive SD.end() and point at a subsequently mounted card.
patch("Audio.cpp", (
    ("""                m_audiofile.close();
            }
        }
        m_dataMode = AUDIO_NONE;""",
     """                m_audiofile.close();
            }
        } else if (m_audiofile) {
            m_audiofile.close();
        }
        m_dataMode = AUDIO_NONE;"""),
))

# Count accepted bytes at the actual ring boundaries (including HLS).
# Totals are modulo 2^32. The dashboard computes interval deltas.
patch("Audio.h", (
    ("    void bytesWritten(size_t bytes);",
     """    void bytesWritten(size_t bytes);
    std::atomic<uint32_t> incomingBytes{0}, consumedBytes{0};"""),
    ("    uint32_t         inBufferFilled();",
     """    uint32_t         inBufferFilled();
    uint32_t incomingBytes() const { return InBuff.incomingBytes.load(std::memory_order_relaxed); }
    uint32_t consumedBytes() const { return InBuff.consumedBytes.load(std::memory_order_relaxed); }
    std::atomic<uint32_t> inputUnderruns{0};
    bool inputStarved = false;
    bool timeLocalReads = false;
    uint32_t localReadCount = 0, localReadMicros = 0, localReadBytes = 0;"""),
))
# Match instrumented versions before the bare read embedded in each.
local_branch = "    if (m_dataMode == AUDIO_LOCALFILE) {\n"
read_timer = "        const uint32_t started = timeLocalReads ? micros() : 0;\n"
read_call = "        readed_bytes = m_audiofile.read(buff + offset, len);"
legacy_read_stats = """        if (timeLocalReads && readed_bytes > 0) {
            localReadMicros += micros() - started;
            localReadBytes += readed_bytes;
            ++localReadCount;
        }"""
peak_read_stats = """        if (timeLocalReads && readed_bytes > 0) {
            const uint32_t elapsed = micros() - started;
            if (elapsed > localReadPeak) localReadPeak = elapsed;
            localReadMicros += elapsed;
            localReadBytes += readed_bytes;
            ++localReadCount;
        }"""

patch("Audio.cpp", (
    ("    m_writePtr += bytes;", """    m_writePtr += bytes;
    incomingBytes.fetch_add(bytes, std::memory_order_relaxed);"""),
    ("    m_readPtr += bytes;", """    m_readPtr += bytes;
    consumedBytes.fetch_add(bytes, std::memory_order_relaxed);"""),
    ("""    m_pad.bytesToDecode = InBuff.readSpace();
    m_pad.bytesDecoded = 0;""",
     """    m_pad.bytesToDecode = InBuff.readSpace();
    m_pad.bytesDecoded = 0;
    // An empty input ring while the decoder is requesting data. This
    // measures starvation episodes, not physical losses of S/PDIF lock.
    if (!m_pad.bytesToDecode && !m_f_firstPlayCall && !m_f_allDataReceived && !m_f_haveNewFilePos) {
        if (!inputStarved) inputUnderruns.fetch_add(1, std::memory_order_relaxed);
        inputStarved = true;
    } else {
        inputStarved = false;
    }"""),
    (tuple(local_branch + body for body in (
        read_timer + read_call + "\n" + legacy_read_stats,
        read_call)),
     local_branch + read_timer + read_call + "\n" + peak_read_stats),
))

# A TCP connection is not proof of playback. Latch the first successful PCM
# write, including muted playback. Keep playlist trial accounting independent.
patch("Audio.h", (
    ("    std::atomic<esp_err_t> m_lastI2sEnableResult = ESP_OK;",
     """    std::atomic<esp_err_t> m_lastI2sEnableResult = ESP_OK;
    std::atomic<bool> waitingForRadioPcm{false};"""),
    ("    std::atomic<bool> waitingForRadioPcm{false};",
     """    std::atomic<bool> waitingForRadioPcm{false};
    std::atomic<bool> cancelRadioRead{false};"""),
))
patch("Audio.cpp", (
    ("            if (continueI2S && bytesConsumed &&",
     """            if (continueI2S && bytesConsumed && waitingForRadioPcm.load(std::memory_order_relaxed))
                waitingForRadioPcm.store(false, std::memory_order_release);
            if (continueI2S && bytesConsumed &&"""),
    # Bound the blocking parts of connection setup so the feed task can
    # service a replacement station even when the peer never completes TLS.
    (("""        clientsecure.setInsecure();
        clientsecure.setHandshakeTimeout(6);
    } else {
        clientsecure.useBuiltinCACertBundle();
    }""",
      """        clientsecure.setInsecure();
    } else {
        clientsecure.useBuiltinCACertBundle();
    }"""),
     """        clientsecure.setInsecure();
    } else {
        clientsecure.useBuiltinCACertBundle();
    }
    clientsecure.setHandshakeTimeout(6);"""),
    ("    res = m_client->connect(hwoe.get(), port);",
     "    res = m_client->connect(hwoe.get(), port, 4000);"),
    # A slow server can trickle one header byte per read timeout. Stop and
    # station switches must interrupt the polling loop on the owning task.
    ("""    while (true) {
        res = audioFileRead();
        if (res >= 0) break;""",
     """    while (true) {
        if (cancelRadioRead.load(std::memory_order_relaxed)) return -1;
        res = audioFileRead();
        if (res >= 0) break;"""),
    ("""    while (true) { // read the header first and store it in m_httpRespHdrBuff
        int c = audioFileRead(5000);""",
     """    const uint32_t headerStarted = millis();
    while (true) { // read the header first and store it in m_httpRespHdrBuff
        if (millis() - headerStarted >= 10000) return {};
        int c = audioFileRead(5000);"""),
))

# Keep the policy shared between the application, library and host tests.
policy = (Path(env.subst("$PROJECT_DIR")) / "include/playback_buffer.h").read_bytes()
target = audio_dir / "playback_buffer.h"
if not target.exists() or target.read_bytes() != policy:
    target.write_bytes(policy)

patch("Audio.h", (
    ("    std::atomic<bool> cancelRadioRead{false};",
     """    std::atomic<bool> cancelRadioRead{false};
    uint32_t inputBlock() const { return InBuff.getMaxBlockSize(); }
    uint32_t pcmCapacity() const { return SamplesBuff.getBufsize(); }
    std::atomic<uint32_t> pcmWords{0}, decoderWaits{0};
    bool waitingForBlock = false, localCoasting = false, unstableRadio = false, radioRecovery = false;
    bool canBurstRead() const {
        return m_dataMode == AUDIO_DATA && m_streamType == ST_WEBSTREAM &&
            m_playlistFormat != FORMAT_M3U8 && m_f_stream && !m_f_allDataReceived;
    }
    uint32_t icyBitrate = 0, prefillTarget = 0, radioAttemptAt = 0, localReadPeak = 0;"""),
))
patch("Audio.cpp", (
    ('#include "Audio.h"', '#include "Audio.h"\n#include "playback_buffer.h"'),
    ("    m_nominal_bitrate = 0;\n    m_avr_bitrate = 0;",
     """    m_nominal_bitrate = 0;
    m_avr_bitrate = 0;
    icyBitrate = prefillTarget = 0;
    localCoasting = false;
    pcmWords.store(0, std::memory_order_relaxed);"""),
    ('        //    if (name.equals_icase("icy-br")) { m_nominal_bitrate = value.to_uint32() * 1000; }',
     '''        if (name.equals_icase("icy-br")) {
            const uint32_t kbps = value.to_uint32();
            if (kbps >= 8 && kbps <= 1500) icyBitrate = kbps * 1000;
        }'''),
    # Keep the decoder's private PCM ring on its owning task.
    ("    if (SamplesBuff.bufferFilled()) { playChunk(); } // guard, play samples first",
     """    if (SamplesBuff.bufferFilled()) { playChunk(); } // guard, play samples first
    pcmWords.store(SamplesBuff.bufferFilled(), std::memory_order_relaxed);"""),
    ("    if (!isFile() && !isStream()) return;",
     """    if (!isFile() && !isStream()) return;
    const bool shortBlock = !m_f_allDataReceived && !m_f_haveNewFilePos &&
        !m_pad.lastFrames && m_pad.bytesToDecode < InBuff.getMaxBlockSize();
    if (shortBlock && !waitingForBlock) decoderWaits.fetch_add(1, std::memory_order_relaxed);
    waitingForBlock = shortBlock;"""),
    ("        m_f_firstPlayCall = false;\n        m_audioDataReadPtr = 0;",
     """        m_f_firstPlayCall = false;
        waitingForBlock = false;
        m_audioDataReadPtr = 0;"""),
    # Only gate new SD reads. Preserve seek, EOF, drain and decode processing.
    ("    m_prlf.availableBytes = min(InBuff.writeSpace(), (size_t)(m_audioFileSize - m_audioFilePosition));",
     """    m_prlf.availableBytes = min(InBuff.writeSpace(), (size_t)(m_audioFileSize - m_audioFilePosition));
    if (m_f_stream && !m_f_haveNewFilePos && !m_f_allDataReceived) {
        const size_t capacity = InBuff.getBufsize();
        const size_t filled = InBuff.bufferFilled();
        if (filled <= capacity * 4 / 5) localCoasting = false;
        if (filled >= capacity * 9 / 10) localCoasting = true;
        if (localCoasting && m_audioFileSize - m_audioFilePosition > capacity - filled)
            m_prlf.availableBytes = 0;
    }"""),
))
