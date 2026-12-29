//
// Copyright (C) Microsoft Corporation. All rights reserved.
//

#pragma once

#include "SharedFrame.h"
#include <cstdint>
#include <string>
#include <vector>

class SimpleFrameGenerator
{
public:
    HRESULT Initialize(IMFMediaType* mediaType, const std::wstring& mappingName, const std::wstring& userSid);
    HRESULT CreateFrame(BYTE* scanline, BYTE* allocation, DWORD length, LONG pitch, ULONG rgbMask);

private:
    GUID m_subType = GUID_NULL;
    std::wstring m_sharedMappingName;
    std::wstring m_sharedUserSid;
    s24::frames::SharedFrameReader m_frameReader;
    std::vector<BYTE> m_scratch;
    std::uint64_t m_lastSequence = 0;
    bool m_producerAdvancing = false;
};
