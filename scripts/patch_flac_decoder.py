"""Apply local FLAC fixes to the pinned ESP32-audioI2S 4.0.1 source."""

from pathlib import Path

Import("env")

decoder = (
    Path(env.subst("$PROJECT_LIBDEPS_DIR/$PIOENV"))
    / "ESP32-audioI2S/src/flac_decoder/flac_decoder.cpp"
)
original = decoder.read_bytes()
source = original.decode("utf-8")
newline = "\r\n" if b"\r\n" in original else "\n"

fixes = (
    # The escape marker is all ones for both Rice parameter widths.
    (
        "const int32_t escapeParam = (method == 0 ? 0xF : 0x1E);",
        "const int32_t escapeParam = (1 << paramBits) - 1;",
    ),
    # Reuse the decoder's signed reader, including zero-width partitions.
    (
        """                uint32_t val = readUint(numBits, bytesLeft);
                // Sign extend
                int64_t signedVal = (int64_t)(val << (32 - numBits)) >> (32 - numBits);
                *dst++ = (int32_t)signedVal;""",
        """                *dst++ = numBits == 0 ? 0 : readSignedInt(numBits, bytesLeft);""",
    ),
    # Resolve the sample buffer once instead of indexing the checked PSRAM
    # wrapper for each coefficient of each reconstructed sample.
    (
        """    for (int32_t i = coefs.size(); i < m_numOfOutSamples; i++) {
        int64_t sum = 0;
        for (int32_t j = 0; j < coefs.size(); j++) { sum += m_samplesBuffer[ch][i - 1 - j] * coefs[j]; }
        m_samplesBuffer[ch][i] += (sum >> shift);
    }""",
        """    int64_t* const samples = m_samplesBuffer[ch].get();
    const int32_t* const coefficients = coefs.data();
    const int32_t order = coefs.size();
    for (int32_t i = order; i < m_numOfOutSamples; i++) {
        int64_t sum = 0;
        for (int32_t j = 0; j < order; j++) {
            sum += samples[i - 1 - j] * coefficients[j];
        }
        samples[i] += sum >> shift;
    }""",
    ),
    # ps_ptr::size() reports bytes. Comparing it with a sample count caused
    # a fresh allocation and zero-fill for almost every frame.
    (
        "        if (m_samplesBuffer[i].size() == m_numOfOutSamples) continue;",
        "        if (m_samplesBuffer[i].size() / sizeof(int64_t) >= m_numOfOutSamples) continue;",
    ),
    (
        "    coefs.clear();\n    coefs.shrink_to_fit();\n    if (predOrder == 0) coefs.resize(0);",
        "    coefs.clear();\n    if (predOrder == 0) coefs.resize(0);",
    ),
    (
        """    if (m_numOfOutSamples % numPartitions != 0) {""",
        """    if (m_numOfOutSamples % numPartitions != 0 || warmup > m_numOfOutSamples / numPartitions) {""",
    ),
    (
        """    int8_t ret = 0;
    for (int32_t i = 0; i < lpcOrder; i++) {""",
        """    if (lpcOrder > m_numOfOutSamples) return FLAC_ERR;
    int8_t ret = 0;
    for (int32_t i = 0; i < lpcOrder; i++) {""",
    ),
    (
        """    uint8_t ret = 0;
    for (uint8_t i = 0; i < predOrder; i++)""",
        """    if (predOrder > m_numOfOutSamples) return FLAC_ERR;
    uint8_t ret = 0;
    for (uint8_t i = 0; i < predOrder; i++)""",
    ),
    (
        """    while (m_flacBitBufferLen < nBits) {
        uint8_t temp""",
        """    if (nBits == 0 || m_f_bitReaderError) return 0;
    while (m_flacBitBufferLen < nBits) {
        if (!m_f_oggWrapper && *bytesLeft <= 0) {
            m_f_bitReaderError = true;
            return 0;
        }
        uint8_t temp""",
    ),
    (
        "    const uint32_t mask[33] =",
        "    static constexpr uint32_t mask[33] =",
    ),
    (
        """                    FLAC_LOG_ERROR("error in bitreader");
                    m_f_bitReaderError = true;
                    break;""",
        """                    FLAC_LOG_ERROR("error in bitreader");
                    m_f_bitReaderError = true;
                    return 0;""",
    ),
    (
        """    if (m_flacStatus != OUT_SAMPLES) {
        m_rIndex = 0;
        m_flacInptr = inbuf;
    }""",
        """    if (m_flacStatus != OUT_SAMPLES || !m_f_oggWrapper) {
        // Native input advances between calls even while PCM is being drained.
        m_rIndex = 0;
        m_flacInptr = inbuf;
    }""",
    ),
    (
        """        int32_t ret = decodeSubframes(bytesLeft);
        if (ret != 0) return ret;
        m_flacStatus = OUT_SAMPLES;""",
        """        int32_t ret = decodeSubframes(bytesLeft);
        if (ret != 0 || m_f_bitReaderError || (!m_f_oggWrapper && *bytesLeft < 2)) {
            m_flacStatus = DECODE_FRAME;
            return FLAC_ERR;
        }
        m_flacStatus = OUT_SAMPLES;""",
    ),
    (
        "    if (inbuf[0] != 0xFF || inbuf[1] != 0xF8) {",
        "    if (*bytesLeft < 2 || inbuf[0] != 0xFF || (inbuf[1] & 0xFE) != 0xF8) {",
    ),
    (
        """    m_rIndex = 0;
    m_flac_bitBuffer = 0;
    coefs.clear();""",
        """    m_rIndex = 0;
    m_flac_bitBuffer = 0;
    m_flacBitBufferLen = 0;
    m_f_bitReaderError = false;
    coefs.clear();""",
    ),
    (
        """    const uint8_t neededChannels =""",
        """    if (m_f_bitReaderError) return FLAC_ERR;
    const uint8_t neededChannels =""",
    ),
    (
        "        for (int32_t ch = 0; ch < FLACMetadataBlock->numChannels; ch++) decodeSubframe(FLACMetadataBlock->bitsPerSample, ch, bytesLeft);",
        """        for (int32_t ch = 0; ch < FLACMetadataBlock->numChannels; ch++) {
            if (decodeSubframe(FLACMetadataBlock->bitsPerSample, ch, bytesLeft) != FLAC_NONE) return FLAC_ERR;
        }""",
    ),
    (
        """        decodeSubframe(FLACMetadataBlock->bitsPerSample + (FLACFrameHeader->chanAsgn == 9 ? 1 : 0), 0, bytesLeft);
        decodeSubframe(FLACMetadataBlock->bitsPerSample + (FLACFrameHeader->chanAsgn == 9 ? 0 : 1), 1, bytesLeft);""",
        """        if (decodeSubframe(FLACMetadataBlock->bitsPerSample + (FLACFrameHeader->chanAsgn == 9 ? 1 : 0), 0, bytesLeft) != FLAC_NONE ||
            decodeSubframe(FLACMetadataBlock->bitsPerSample + (FLACFrameHeader->chanAsgn == 9 ? 0 : 1), 1, bytesLeft) != FLAC_NONE) return FLAC_ERR;""",
    ),
    (
        """        while (readUint(1, bytesLeft) == 0) { shift++; }
    }
    sampleDepth -= shift;""",
        """        while (shift < sampleDepth && !m_f_bitReaderError && readUint(1, bytesLeft) == 0) { shift++; }
    }
    if (shift >= sampleDepth || m_f_bitReaderError) return FLAC_ERR;
    sampleDepth -= shift;""",
    ),
    (
        """    int64_t*      sampleBase = m_samplesBuffer[ch].get();

    for""",
        """    int64_t*      sampleBase = m_samplesBuffer[ch].get();

    // Native FLAC can count the unary quotient a byte at a time. Ogg keeps
    // using the page-aware bit reader to cross packet boundaries.
    const auto readUnary = [&]() -> uint32_t {
        uint32_t zeros = 0;
        if (m_f_oggWrapper) {
            while (!m_f_bitReaderError && readUint(1, bytesLeft) == 0) ++zeros;
            return zeros;
        }
        if (m_flacBitBufferLen) {
            const uint32_t unread = uint32_t(m_flac_bitBuffer) << (32 - m_flacBitBufferLen);
            if (unread) {
                const uint32_t leading = __builtin_clz(unread);
                m_flacBitBufferLen -= leading + 1;
                return leading;
            }
            zeros = m_flacBitBufferLen;
            m_flacBitBufferLen = 0;
        }
        while (*bytesLeft > 0) {
            const uint32_t byte = m_flacInptr[m_rIndex++];
            --*bytesLeft;
            if (byte) {
                const uint32_t leading = __builtin_clz(byte) - 24;
                m_flac_bitBuffer = byte;
                m_flacBitBufferLen = 7 - leading;
                return zeros + leading;
            }
            zeros += 8;
        }
        m_f_bitReaderError = true;
        return 0;
    };

    for""",
    ),
    (
        """                uint32_t val = 0;
                // Inline Rice unary prefix
                while (readUint(1, bytesLeft) == 0) {
                    val++;
                    if (m_f_bitReaderError) { break; }
                }

                // Append remainder bits
                val = (val << param) | readUint(param, bytesLeft);""",
        """                const uint32_t quotient = readUnary();
                if (m_f_bitReaderError || quotient > (UINT32_MAX >> param)) return FLAC_ERR;
                const uint32_t val = (quotient << param) | readUint(param, bytesLeft);""",
    ),
)

for before, after in fixes:
    before = before.replace("\n", newline)
    after = after.replace("\n", newline)
    if source.count(after) == 1:
        continue
    if source.count(before) == 1:
        source = source.replace(before, after)
    elif source.count(after) != 1:
        raise RuntimeError(f"Unexpected FLAC decoder source in {decoder}; review the local fixes")

patched = source.encode("utf-8")
if patched != original:
    decoder.write_bytes(patched)
