#pragma once

#include <cstddef>
#include <cwchar>

class AppendTierPackPath final {
public:
    static bool ReadParent(const wchar_t* tierPrefix, const wchar_t* packName,
                           wchar_t (&parentRevision)[32]) noexcept {
        parentRevision[0] = L'\0';
        if (_wcsicmp(packName, L"NDF_Win.dat") == 0) {
            return __MatchesDataRoot(tierPrefix, std::wcslen(tierPrefix));
        }

        const wchar_t* parentSeparator = std::wcsrchr(tierPrefix, L'\\');
        if (!parentSeparator || !__MatchesDataRoot(tierPrefix, parentSeparator - tierPrefix)) {
            return false;
        }

        const wchar_t* parent = parentSeparator + 1;
        const std::size_t parentLength = std::wcslen(parent);
        if (parentLength == 0 || parentLength >= sizeof(parentRevision) / sizeof(parentRevision[0])) {
            return false;
        }
        std::wmemcpy(parentRevision, parent, parentLength + 1);
        return true;
    }

private:
    static bool __MatchesDataRoot(const wchar_t* path, std::size_t length) noexcept {
        constexpr wchar_t GAME_DATA_ROOT[] = L"Data\\WarGame\\PC";
        constexpr std::size_t GAME_DATA_ROOT_LENGTH = sizeof(GAME_DATA_ROOT) / sizeof(GAME_DATA_ROOT[0]) - 1;
        if (length < GAME_DATA_ROOT_LENGTH) {
            return false;
        }
        const std::size_t rootOffset = length - GAME_DATA_ROOT_LENGTH;
        return (rootOffset == 0 || path[rootOffset - 1] == L'\\')
            && _wcsnicmp(path + rootOffset, GAME_DATA_ROOT, GAME_DATA_ROOT_LENGTH) == 0;
    }
};
