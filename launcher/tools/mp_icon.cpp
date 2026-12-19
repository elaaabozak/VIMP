// mp_icon: makes VI-MP's game program from VI-SP.exe. Usage: mp_icon <VI-SP.exe> <VI-MP.exe>
// Copies the program and makes its second icon (VI-MP's, resources/vi-sp.rc "2 ICON vi-mp.ico") the
// first one, the one Windows shows for the file: the same program, VI-MP's look in File Explorer.
// Part of VI (GPL-3.0-or-later).
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cwchar>
#include <vector>

#pragma pack(push, 2)
struct GroupEntry   // GRPICONDIRENTRY
{
    BYTE width, height, colours, reserved;
    WORD planes, bits;
    DWORD bytes;
    WORD id;
};
struct GroupHeader   // GRPICONDIR
{
    WORD reserved, type, count;
};
#pragma pack(pop)

namespace
{
    std::vector<BYTE> Resource(HMODULE m, LPCWSTR type, LPCWSTR name)
    {
        HRSRC r = FindResourceW(m, name, type);
        HGLOBAL g = r ? LoadResource(m, r) : nullptr;
        if (!g)
            return {};
        const BYTE* p = static_cast<const BYTE*>(LockResource(g));
        return std::vector<BYTE>(p, p + SizeofResource(m, r));
    }
}

int wmain(int argc, wchar_t** argv)
{
    if (argc != 3)
    {
        std::fwprintf(stderr, L"usage: mp_icon <VI-SP.exe> <VI-MP.exe>\n");
        return 2;
    }
    if (!CopyFileW(argv[1], argv[2], FALSE))
    {
        std::fwprintf(stderr, L"mp_icon: cannot copy to %s (in use?)\n", argv[2]);
        return 1;
    }
    HMODULE m = LoadLibraryExW(argv[1], nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (!m)
        return 1;
    std::vector<BYTE> group = Resource(m, RT_GROUP_ICON, MAKEINTRESOURCEW(2));
    if (group.size() < sizeof(GroupHeader))
    {
        FreeLibrary(m);
        std::fwprintf(stderr, L"mp_icon: no second icon in %s; copied as is\n", argv[1]);
        return 0;
    }
    const auto* head = reinterpret_cast<const GroupHeader*>(group.data());
    auto* entries = reinterpret_cast<GroupEntry*>(group.data() + sizeof(GroupHeader));
    // Its images under new ids (after any already there), then the group as icon 1.
    HANDLE u = BeginUpdateResourceW(argv[2], FALSE);
    if (!u)
    {
        FreeLibrary(m);
        return 1;
    }
    for (WORD i = 0; i < head->count; ++i)
    {
        std::vector<BYTE> image = Resource(m, RT_ICON, MAKEINTRESOURCEW(entries[i].id));
        const WORD id = static_cast<WORD>(200 + i);
        UpdateResourceW(u, RT_ICON, MAKEINTRESOURCEW(id), MAKELANGID(LANG_NEUTRAL, SUBLANG_NEUTRAL), image.data(), static_cast<DWORD>(image.size()));
        entries[i].id = id;
    }
    // Icon 1 is written under the language of the one there (rc gives US English unless told).
    WORD lang = MAKELANGID(LANG_NEUTRAL, SUBLANG_NEUTRAL);
    EnumResourceLanguagesW(m, RT_GROUP_ICON, MAKEINTRESOURCEW(1),
                           [](HMODULE, LPCWSTR, LPCWSTR, WORD found, LONG_PTR out) -> BOOL {
                               *reinterpret_cast<WORD*>(out) = found;
                               return FALSE;
                           },
                           reinterpret_cast<LONG_PTR>(&lang));
    UpdateResourceW(u, RT_GROUP_ICON, MAKEINTRESOURCEW(1), lang, group.data(), static_cast<DWORD>(group.size()));
    FreeLibrary(m);
    if (!EndUpdateResourceW(u, FALSE))
    {
        std::fwprintf(stderr, L"mp_icon: could not write the icon into %s\n", argv[2]);
        return 1;
    }
    std::wprintf(L"mp_icon: %s made with VI-MP's icon\n", argv[2]);
    return 0;
}
