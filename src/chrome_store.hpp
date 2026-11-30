#pragma once

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

namespace still {
struct StoreExtensionPackage {
    std::filesystem::path folder;
    std::wstring name, version, permissions;
    bool keep{};
    ~StoreExtensionPackage();
};

std::wstring chrome_store_id(std::wstring_view url);
bool valid_chrome_store_id(std::wstring_view id);
std::shared_ptr<StoreExtensionPackage> prepare_chrome_store_extension(
    const std::filesystem::path& root, const std::wstring& id, const std::wstring& runtime);
}
