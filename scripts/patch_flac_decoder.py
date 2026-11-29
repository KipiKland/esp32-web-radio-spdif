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
)

for before, after in fixes:
    before = before.replace("\n", newline)
    after = after.replace("\n", newline)
    if source.count(before) == 1:
        source = source.replace(before, after)
    elif source.count(after) != 1:
        raise RuntimeError(f"Unexpected FLAC decoder source in {decoder}; review the local fixes")

patched = source.encode("utf-8")
if patched != original:
    decoder.write_bytes(patched)
