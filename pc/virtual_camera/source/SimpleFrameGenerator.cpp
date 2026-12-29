//
// Copyright (C) Microsoft Corporation. All rights reserved.
//
#include "pch.h"

#include <algorithm>

namespace {
using namespace s24::frames;

std::uint32_t rgb709(int y, int red, int green, int blue, std::uint32_t alpha) noexcept {
    const int luma = 298 * (y - 16) + 128;
    const auto r = static_cast<std::uint32_t>(std::clamp((luma + red) >> 8, 0, 255));
    const auto g = static_cast<std::uint32_t>(std::clamp((luma + green) >> 8, 0, 255));
    const auto b = static_cast<std::uint32_t>(std::clamp((luma + blue) >> 8, 0, 255));
    return alpha | (r << 16) | (g << 8) | b;
}

void bgra_to_nv12_bt709(const BYTE* bgra, BYTE* dstY, LONG pitch) noexcept {
    BYTE* dstUV = dstY + static_cast<std::size_t>(pitch) * height;
    const std::size_t rowBytes = static_cast<std::size_t>(width) * 4;
    for (UINT y = 0; y < height; y += 2) {
        const BYTE* topSrc = bgra + static_cast<std::size_t>(y) * rowBytes;
        const BYTE* botSrc = topSrc + rowBytes;
        BYTE* topY = dstY + static_cast<std::size_t>(y) * pitch;
        BYTE* botY = topY + pitch;
        BYTE* uvRow = dstUV + static_cast<std::size_t>(y / 2) * pitch;
        for (UINT x = 0; x < width; x += 2) {
            const BYTE* p00 = topSrc + x * 4;
            const BYTE* p01 = p00 + 4;
            const BYTE* p10 = botSrc + x * 4;
            const BYTE* p11 = p10 + 4;

            auto luma = [](const BYTE* p) noexcept -> BYTE {
                // BT.709 Limited: Y = 16 + (47*R + 157*G + 16*B) / 256
                const int val = 16 + ((47 * p[2] + 157 * p[1] + 16 * p[0] + 128) >> 8);
                return static_cast<BYTE>(std::clamp(val, 16, 235));
            };
            topY[x] = luma(p00);
            topY[x + 1] = luma(p01);
            botY[x] = luma(p10);
            botY[x + 1] = luma(p11);

            const int rAvg = (p00[2] + p01[2] + p10[2] + p11[2] + 2) >> 2;
            const int gAvg = (p00[1] + p01[1] + p10[1] + p11[1] + 2) >> 2;
            const int bAvg = (p00[0] + p01[0] + p10[0] + p11[0] + 2) >> 2;
            // BT.709 Limited Cb/Cr
            const int cb = 128 + ((-26 * rAvg - 87 * gAvg + 112 * bAvg + 128) >> 8);
            const int cr = 128 + ((112 * rAvg - 102 * gAvg - 10 * bAvg + 128) >> 8);
            uvRow[x] = static_cast<BYTE>(std::clamp(cb, 16, 240));
            uvRow[x + 1] = static_cast<BYTE>(std::clamp(cr, 16, 240));
        }
    }
}
} // namespace

HRESULT SimpleFrameGenerator::Initialize(IMFMediaType* mediaType, const std::wstring& mappingName,
                                         const std::wstring& userSid)
{
    UINT32 frameWidth{}, frameHeight{};
    RETURN_IF_FAILED(MFGetAttributeSize(mediaType, MF_MT_FRAME_SIZE, &frameWidth, &frameHeight));
    RETURN_HR_IF(MF_E_INVALIDMEDIATYPE, frameWidth != width || frameHeight != height);
    RETURN_IF_FAILED(mediaType->GetGUID(MF_MT_SUBTYPE, &m_subType));
    RETURN_HR_IF(MF_E_UNSUPPORTED_FORMAT, m_subType != MFVideoFormat_NV12 && m_subType != MFVideoFormat_RGB32);
    m_sharedMappingName = mappingName;
    m_sharedUserSid = userSid;
    m_lastSequence = 0;
    m_producerAdvancing = false;
    if (m_frameReader.open_or_create_global(mappingName, userSid)) {
        m_frameReader.set_consumer_format(m_subType == MFVideoFormat_NV12 ? format_nv12 : format_bgra);
    }
    return S_OK;
}

HRESULT SimpleFrameGenerator::CreateFrame(BYTE* scanline, BYTE* allocation, DWORD length,
                                          LONG pitch, ULONG rgbMask)
{
    RETURN_HR_IF_NULL(E_INVALIDARG, scanline);
    RETURN_HR_IF_NULL(E_INVALIDARG, allocation);
    const bool nv12 = m_subType == MFVideoFormat_NV12;
    const LONG rowBytes = width * (nv12 ? 1 : 4);
    const auto stride = pitch < 0 ? -static_cast<std::ptrdiff_t>(pitch) : pitch;
    RETURN_HR_IF(MF_E_BUFFERTOOSMALL, stride < rowBytes || (nv12 && pitch < 0));

    const auto offset = scanline - allocation;
    const auto lastRow = offset + static_cast<std::ptrdiff_t>(pitch) * (height - 1);
    const auto end = nv12 ? offset + stride * (height + height / 2) : std::max(offset, lastRow) + rowBytes;
    RETURN_HR_IF(MF_E_BUFFERTOOSMALL, std::min(offset, lastRow) < 0 || end > length);

    const bool mapped = m_frameReader.open_or_create_global(m_sharedMappingName, m_sharedUserSid);
    if (mapped) {
        m_frameReader.set_consumer_format(nv12 ? format_nv12 : format_bgra);
        // Short hybrid wait (max 2ms) only while producer is actively advancing frames.
        if (m_producerAdvancing) {
            m_frameReader.wait_for_new_frame(m_lastSequence, 2);
        }
    }

    std::uint32_t fmt = format_none;
    std::uint64_t seq = m_lastSequence;
    auto updateSeq = [&](std::uint64_t nextSeq) noexcept {
        m_producerAdvancing = (nextSeq != 0 && nextSeq != m_lastSequence);
        m_lastSequence = nextSeq;
    };

    if (nv12) {
        if (mapped && m_frameReader.copy_latest(scanline, pitch, width, height, format_nv12, &fmt, &seq)) {
            updateSeq(seq);
            return S_OK;
        }
        if (mapped) {
            m_scratch.resize(bgra_bytes);
            if (m_frameReader.copy_latest(m_scratch.data(), static_cast<LONG>(width * 4), width, height,
                                          format_bgra, &fmt, &seq)) {
                updateSeq(seq);
                bgra_to_nv12_bt709(m_scratch.data(), scanline, pitch);
                return S_OK;
            }
        }
        m_producerAdvancing = false;
        fill_no_signal_nv12(scanline, pitch, width, height);
        return S_OK;
    }

    // Consumer negotiated RGB32 (BGRA layout). Fast path: zero-conversion copy when producer writes BGRA.
    if (mapped && m_frameReader.copy_latest(scanline, pitch, width, height, format_bgra, &fmt, &seq)) {
        updateSeq(seq);
        return S_OK;
    }

    // Fallback: producer wrote NV12 BT.709 Limited; convert to RGB32.
    m_scratch.resize(frame_bytes);
    if (!mapped || !m_frameReader.copy_latest(m_scratch.data(), static_cast<LONG>(width), width, height,
                                              format_nv12, &fmt, &seq)) {
        m_producerAdvancing = false;
        fill_no_signal_bgra(scanline, pitch, width, height, static_cast<std::uint32_t>(rgbMask) & 0xff000000u);
        return S_OK;
    }
    updateSeq(seq);

    const auto alpha = static_cast<std::uint32_t>(rgbMask) & 0xff000000u;
    const auto* yPlane = m_scratch.data();
    const auto* uvPlane = yPlane + y_bytes;
    for (UINT y = 0; y < height; y += 2) {
        auto* top = reinterpret_cast<std::uint32_t*>(scanline + static_cast<std::ptrdiff_t>(y) * pitch);
        auto* bottom = reinterpret_cast<std::uint32_t*>(scanline + static_cast<std::ptrdiff_t>(y + 1) * pitch);
        const auto* luma = yPlane + y * width;
        const auto* chroma = uvPlane + (y / 2) * width;
        for (UINT x = 0; x < width; x += 2) {
            const int u = chroma[x] - 128;
            const int v = chroma[x + 1] - 128;
            const int r = 459 * v;
            const int g = -55 * u - 136 * v;
            const int b = 541 * u;
            top[x] = rgb709(luma[x], r, g, b, alpha);
            top[x + 1] = rgb709(luma[x + 1], r, g, b, alpha);
            bottom[x] = rgb709(luma[x + width], r, g, b, alpha);
            bottom[x + 1] = rgb709(luma[x + width + 1], r, g, b, alpha);
        }
    }
    return S_OK;
}
