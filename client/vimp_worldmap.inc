// VI-MP: the world for VI-Browser's Home map, 150 x 62 cells (equirectangular, 78N..56S, 180W..180E).
// Made from the global-land-mask package (MIT, Todd Karin; NOAA GLOBE data); one row a string, 4 cells a hex digit.
// Part of VI-MP (GPL-3.0-or-later).
    constexpr int kWorldW = 150, kWorldH = 62;
    constexpr float kWorldLat0 = 78.0f, kWorldLat1 = -56.0f;
    const char* const kWorldRows[kWorldH] = {
        "0000000417c3ffffe000000000000700000000",
        "000000381fc01fffe00000001001ffc00c0000",
        "000001fe73e00fffc0000000408fffff830000",
        "00f8003f1bfe0fff40000f0001fffffffffc00",
        "83fffffffd9e07fe00007ff5bffffffffffffc",
        "f7ffffffff0f87f01800fffffffffffffffffc",
        "00fffffffd8707c03001f7fffffffffffffff8",
        "03fffffff03803800007cffffffffffffffff0",
        "01e87ffff03c00000007e7ffffffffffffe300",
        "00603ffff81f800000c0cffffffffffff80e00",
        "00000fffff3fc00000430ffffffffffff00e00",
        "000007ffffbff0000167fffffffffffffe0800",
        "000003ffffffe000007ffffffffffffffe0000",
        "000001ffffff3800003ffffffffffffffe0000",
        "000001ffffff0000003fffdffffffffffa0000",
        "000001ffffff8000003f7e5ffffffffff20000",
        "000001fffffc000001f0be0fffffffff820000",
        "000001fffff0000001e25bfffffffffb840000",
        "000000ffffe0000001e00bfffffffff9840000",
        "000000ffffe00000009f003ffffffff89c0000",
        "0000003fffc0000000ff003ffffffff8700000",
        "0000003fff80000001ffdc7ffffffffc000000",
        "0000001ff480000001fffffefffffffc000000",
        "0000001fe0c0000007ffffbf7ffffff8000000",
        "0000000be000000007ffffff03fffff8000000",
        "00000001c0c000000fffffdff0ffffe4000000",
        "00000001e63000000fffffffe0fe7f00000000",
        "00000000fe0400000fffffefe07c3e84000000",
        "000000003e0000000fffffe780383f04000000",
        "00000000070000000ffffff700300f84000000",
        "00000000010000000ffffff800300f80000000",
        "00000000019f800007ffffff00100302000000",
        "00000000007fc00003ffffff00080803000000",
        "00000000001ff80001e7fffe00000410000000",
        "00000000001ffc000001fffe00001430000000",
        "00000000003ffc000001fffc00000cf0800000",
        "00000000007fff000001fff800000470200000",
        "00000000007fffe00001fff0000006743c0000",
        "00000000007ffff00000ffe0000002000f4000",
        "00000000003ffff00000ffe0000001c0078000",
        "00000000003ffff00000fff00000000000c000",
        "00000000001ffff000007ff000000000220000",
        "00000000001fffe00000fff100000000720000",
        "00000000000fffe00000fff300000001f30000",
        "000000000007ffe00000ffc700000003ff0000",
        "000000000003ffc00000ffc60000000fff8000",
        "000000000003ffc000007fc60000003fffc000",
        "000000000003fe0000007fc60000003fffe000",
        "000000000007fe0000007f800000003fffe000",
        "000000000007fc0000003f000000001fffe000",
        "000000000007fc0000003f000000001fffe000",
        "000000000007f80000001e000000001e1fc000",
        "000000000007e000000000000000000007c000",
        "00000000000fe0000000000000000000078008",
        "00000000000f80000000000000000000000008",
        "00000000000f00000000000000000000018030",
        "00000000000f00000000000000000000000060",
        "00000000000e00000000000000000000000040",
        "00000000000e00000000000000000000000000",
        "00000000000e00000000000000000000000000",
        "00000000000e00000000000000000000000000",
        "00000000000200000000000000000000000000",
    };

    // Where a server's country (its 2 letters) shows on the map: about the middle of the country.
    struct CountryPlace { const char* code; float lat, lon; };
    const CountryPlace kCountryPlaces[] = {
        { "FR", 46.6f, 2.4f }, { "DE", 51.1f, 10.4f }, { "GB", 53.0f, -1.5f }, { "IE", 53.2f, -8.0f }, { "ES", 40.2f, -3.7f }, { "PT", 39.6f, -8.0f },
        { "IT", 42.8f, 12.5f }, { "BE", 50.6f, 4.6f }, { "NL", 52.2f, 5.6f }, { "LU", 49.8f, 6.1f }, { "CH", 46.8f, 8.2f }, { "AT", 47.6f, 14.1f },
        { "PL", 52.1f, 19.4f }, { "CZ", 49.8f, 15.5f }, { "SK", 48.7f, 19.7f }, { "HU", 47.2f, 19.4f }, { "RO", 45.9f, 24.9f },
        { "BG", 42.7f, 25.3f }, { "GR", 39.1f, 22.0f }, { "HR", 45.1f, 15.6f }, { "RS", 44.0f, 20.9f }, { "SI", 46.1f, 14.8f },
        { "BA", 44.2f, 17.8f }, { "AL", 41.1f, 20.0f }, { "UA", 49.0f, 31.4f }, { "BY", 53.7f, 28.0f }, { "LT", 55.2f, 23.9f },
        { "LV", 56.9f, 24.6f }, { "EE", 58.6f, 25.0f }, { "FI", 64.5f, 26.0f }, { "SE", 62.0f, 15.0f }, { "NO", 61.0f, 9.0f }, { "DK", 56.0f, 9.5f },
        { "IS", 64.9f, -18.6f }, { "RU", 56.0f, 45.0f }, { "TR", 39.0f, 35.2f }, { "IL", 31.4f, 35.0f }, { "MA", 31.8f, -7.1f },
        { "DZ", 28.0f, 2.6f }, { "TN", 34.0f, 9.5f }, { "EG", 26.8f, 30.8f }, { "SN", 14.5f, -14.5f }, { "CI", 7.5f, -5.5f }, { "NG", 9.1f, 8.7f },
        { "CM", 5.7f, 12.4f }, { "KE", 0.2f, 37.9f }, { "ZA", -29.0f, 24.7f }, { "SA", 23.9f, 45.1f }, { "AE", 24.0f, 54.0f }, { "QA", 25.3f, 51.2f },
        { "IN", 22.0f, 79.0f }, { "PK", 30.4f, 69.3f }, { "TH", 15.9f, 100.9f }, { "VN", 16.0f, 107.8f }, { "MY", 4.2f, 102.0f },
        { "SG", 1.35f, 103.8f }, { "ID", -2.5f, 117.9f }, { "PH", 12.9f, 121.8f }, { "CN", 35.0f, 103.8f }, { "HK", 22.3f, 114.2f },
        { "TW", 23.7f, 121.0f }, { "KR", 36.5f, 127.9f }, { "JP", 36.2f, 138.3f }, { "AU", -25.3f, 133.8f }, { "NZ", -41.0f, 174.0f },
        { "US", 39.0f, -97.0f }, { "CA", 56.1f, -106.3f }, { "MX", 23.6f, -102.5f }, { "GT", 15.8f, -90.2f }, { "CU", 21.5f, -79.5f },
        { "DO", 18.7f, -70.2f }, { "PR", 18.2f, -66.5f }, { "CO", 4.6f, -74.1f }, { "VE", 7.1f, -66.2f }, { "PE", -9.2f, -75.0f },
        { "CL", -33.4f, -70.7f }, { "AR", -34.6f, -64.0f }, { "BR", -12.0f, -51.9f }, { "UY", -32.5f, -55.8f },
    };

    bool WorldLand(int col, int row)
    {
        if (col < 0 || row < 0 || col >= kWorldW || row >= kWorldH)
            return false;
        const char h = kWorldRows[row][col / 4];
        const int v = h >= 'a' ? h - 'a' + 10 : h - '0';
        return ((v >> (3 - col % 4)) & 1) != 0;
    }

    // A country's place, false when the list does not have it.
    bool CountryLatLon(const std::wstring& code, float& lat, float& lon)
    {
        if (code.size() != 2)
            return false;
        for (const CountryPlace& p : kCountryPlaces)
            if (p.code[0] == static_cast<char>(std::towupper(code[0])) && p.code[1] == static_cast<char>(std::towupper(code[1])))
            {
                lat = p.lat;
                lon = p.lon;
                return true;
            }
        return false;
    }

    // This PC's country (Windows' region), for servers that give none.
    std::wstring LocaleCountry()
    {
        // Windows' "Country or region" (Settings > Time & language > Region) first: the language's country
        // (en-US on an English Windows in France) showed "US" for a player in France (2026-12-13).
        wchar_t buffer[16] = {};
        const GEOID geo = GetUserGeoID(GEOCLASS_NATION);
        if (geo != GEOID_NOT_AVAILABLE && GetGeoInfoW(geo, GEO_ISO2, buffer, 16, 0) == 3)
            return buffer;
        if (GetLocaleInfoW(LOCALE_USER_DEFAULT, LOCALE_SISO3166CTRYNAME, buffer, 16) == 3)
            return buffer;
        return L"US";
    }
