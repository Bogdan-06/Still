#include "chrome_store.hpp"

#include <windows.h>
#include <winhttp.h>
#include <wincrypt.h>
#include <bcrypt.h>
#include <objbase.h>
#include <miniz.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <span>
#include <stdexcept>
#include <vector>

namespace still {
namespace {
using Bytes = std::span<const BYTE>;
using Json = nlohmann::ordered_json;
constexpr size_t download_limit = 64 * 1024 * 1024;
constexpr size_t unpack_limit = 192 * 1024 * 1024;
// Production Chrome Web Store SPKI hash from Chromium's crx_verifier.cc.
constexpr std::array<BYTE, 32> publisher_hash{
    0x61, 0xf7, 0xf2, 0xa6, 0xbf, 0xcf, 0x74, 0xcd, 0x0b, 0xc1, 0xfe,
    0x24, 0x97, 0xcc, 0x9b, 0x04, 0x25, 0x4c, 0x65, 0x8f, 0x79, 0xf2,
    0x14, 0x53, 0x92, 0x86, 0x7e, 0xa8, 0x36, 0x63, 0x67, 0xcf};

void require(bool valid, const char* message) {
    if (!valid) throw StoreExtensionError(message);
}

std::vector<BYTE> download(const std::wstring& id, const std::wstring& runtime) {
    const auto end = runtime.find_first_not_of(L"0123456789.");
    const auto version = runtime.substr(0, end);
    require(!version.empty() && version.size() <= 32, "Unknown WebView2 version");
    using Internet = std::unique_ptr<void, decltype(&WinHttpCloseHandle)>;
    Internet session(WinHttpOpen(L"Still", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0),
        WinHttpCloseHandle);
    require(bool(session) && WinHttpSetTimeouts(session.get(), 8000, 8000, 8000, 8000),
        "Could not start the store download");
    Internet connection(WinHttpConnect(session.get(), L"clients2.google.com", INTERNET_DEFAULT_HTTPS_PORT, 0),
        WinHttpCloseHandle);
    require(bool(connection), "Could not connect to the Chrome Web Store");
    const auto query = L"/service/update2/crx?response=redirect&acceptformat=crx3&prodversion=" + version +
        L"&x=id%3D" + id + L"%26installsource%3Dondemand%26uc";
    Internet request(WinHttpOpenRequest(connection.get(), L"GET", query.c_str(), nullptr, nullptr, nullptr,
        WINHTTP_FLAG_SECURE), WinHttpCloseHandle);
    require(bool(request), "Could not request the extension");
    DWORD disabled = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
    DWORD redirects = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
    require(WinHttpSetOption(request.get(), WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled)) &&
        WinHttpSetOption(request.get(), WINHTTP_OPTION_REDIRECT_POLICY, &redirects, sizeof(redirects)) &&
        WinHttpSendRequest(request.get(), nullptr, 0, nullptr, 0, 0, 0) &&
        WinHttpReceiveResponse(request.get(), nullptr), "The store download failed");
    DWORD status{}, length = sizeof(status);
    require(WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        nullptr, &status, &length, nullptr), "Could not read the Chrome Web Store response");
    if (status == 204 || status == 404)
        throw StoreExtensionError("The Chrome Web Store has no compatible public package for this extension.");
    if (status != 200)
        throw StoreExtensionError("Chrome Web Store download failed (HTTP " + std::to_string(status) + ").");
    std::vector<BYTE> bytes;
    std::array<BYTE, 32768> chunk{};
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(35);
    for (;;) {
        DWORD read{};
        require(std::chrono::steady_clock::now() < deadline &&
            WinHttpReadData(request.get(), chunk.data(), DWORD(chunk.size()), &read), "The store download timed out");
        if (!read) break;
        require(bytes.size() + read <= download_limit, "The extension download is too large");
        bytes.insert(bytes.end(), chunk.begin(), chunk.begin() + read);
    }
    return bytes;
}

uint32_t little32(Bytes bytes) {
    return uint32_t(bytes[0]) | (uint32_t(bytes[1]) << 8) |
        (uint32_t(bytes[2]) << 16) | (uint32_t(bytes[3]) << 24);
}

uint64_t varint(Bytes& input) {
    uint64_t value{};
    for (unsigned shift = 0; shift < 64 && !input.empty(); shift += 7) {
        const auto byte = input.front();
        input = input.subspan(1);
        require(shift < 63 || byte <= 1, "Invalid CRX field");
        value |= uint64_t(byte & 127) << shift;
        if (byte < 128) return value;
    }
    throw std::runtime_error("Invalid CRX field");
}

// Parse only the protobuf wire types used by CRX3, skipping unknown fields.
template<class Visitor>
void read_fields(Bytes input, Visitor visit) {
    while (!input.empty()) {
        const auto tag = varint(input);
        require((tag >> 3) != 0, "Invalid CRX tag");
        uint64_t size{};
        switch (tag & 7) {
        case 0: varint(input); continue;
        case 1: size = 8; break;
        case 2: size = varint(input); break;
        case 5: size = 4; break;
        default: throw std::runtime_error("Invalid CRX field type");
        }
        require(size <= input.size(), "Truncated CRX field");
        if ((tag & 7) == 2) visit(tag >> 3, input.first(size_t(size)));
        input = input.subspan(size_t(size));
    }
}

std::array<BYTE, 32> sha256(Bytes bytes) {
    std::array<BYTE, 32> hash{};
    DWORD size = DWORD(hash.size());
    require(CryptHashCertificate2(BCRYPT_SHA256_ALGORITHM, 0, nullptr, bytes.data(), DWORD(bytes.size()),
        hash.data(), &size) && size == hash.size(), "Could not hash the extension");
    return hash;
}

template<typename T>
std::unique_ptr<T, decltype(&LocalFree)> decode(LPCSTR format, Bytes input) {
    T* value{};
    DWORD size{};
    require(CryptDecodeObjectEx(X509_ASN_ENCODING, format, input.data(), DWORD(input.size()),
        CRYPT_DECODE_ALLOC_FLAG, nullptr, &value, &size), "Invalid CRX signing proof");
    return {value, LocalFree};
}

void verify_proof(Bytes key, Bytes signature, bool rsa, const std::array<BYTE, 32>& digest) {
    const auto info = decode<CERT_PUBLIC_KEY_INFO>(X509_PUBLIC_KEY_INFO, key);
    BCRYPT_KEY_HANDLE raw_key{};
    require(CryptImportPublicKeyInfoEx2(X509_ASN_ENCODING, info.get(), 0, nullptr, &raw_key), "Invalid CRX signing key");
    const std::unique_ptr<void, decltype(&BCryptDestroyKey)> imported(raw_key, BCryptDestroyKey);
    BCRYPT_PKCS1_PADDING_INFO pkcs1{BCRYPT_SHA256_ALGORITHM};
    std::vector<BYTE> fixed_signature;
    if (!rsa) {
        const auto ec = decode<CERT_ECC_SIGNATURE>(X509_ECC_SIGNATURE, signature);
        DWORD bits{}, returned{};
        require(BCryptGetProperty(raw_key, BCRYPT_KEY_LENGTH, reinterpret_cast<BYTE*>(&bits), sizeof(bits),
            &returned, 0) >= 0 && bits >= 256 && bits <= 521, "Invalid elliptic curve in CRX proof");
        const auto width = (bits + 7) / 8;
        fixed_signature.resize(2 * width);
        const auto copy_integer = [&](const CRYPT_UINT_BLOB& part, size_t offset) {
            auto size = part.cbData;
            while (size > width && part.pbData[size - 1] == 0) --size;
            require(size > 0 && size <= width, "Invalid CRX signature integer");
            std::reverse_copy(part.pbData, part.pbData + size, fixed_signature.begin() + offset + width - size);
        };
        copy_integer(ec->r, 0);
        copy_integer(ec->s, width);
        signature = fixed_signature;
    }
    auto hash = digest;
    require(BCryptVerifySignature(raw_key, rsa ? &pkcs1 : nullptr, hash.data(), DWORD(hash.size()),
        const_cast<BYTE*>(signature.data()), DWORD(signature.size()), rsa ? BCRYPT_PAD_PKCS1 : 0) >= 0,
        "The extension signature is invalid");
}

struct VerifiedCrx {
    Bytes zip;
    std::string key;
};

VerifiedCrx verify_crx(Bytes bytes, std::wstring_view expected_id) {
    require(bytes.size() > 12 && std::equal(bytes.begin(), bytes.begin() + 4, "Cr24") &&
        little32(bytes.subspan(4)) == 3, "The store did not send a CRX3 package");
    const auto header_size = little32(bytes.subspan(8));
    require(header_size <= 1024 * 1024 && header_size < bytes.size() - 12, "Invalid CRX3 header size");
    struct Proof { Bytes key, signature; bool rsa; };
    std::vector<Proof> proofs;
    Bytes signed_header;
    read_fields(bytes.subspan(12, header_size), [&](auto field, Bytes value) {
        if (field == 10000) signed_header = value;
        if (field != 2 && field != 3) return;
        require(proofs.size() < 16, "Too many CRX proofs");
        Proof proof{{}, {}, field == 2};
        read_fields(value, [&](auto number, Bytes field_bytes) {
            if (number == 1) proof.key = field_bytes;
            if (number == 2) proof.signature = field_bytes;
        });
        require(!proof.key.empty() && !proof.signature.empty(), "Incomplete CRX proof");
        proofs.push_back(proof);
    });
    Bytes declared_id;
    read_fields(signed_header, [&](auto field, Bytes value) { if (field == 1) declared_id = value; });
    require(declared_id.size() == 16, "Invalid signed extension ID");
    std::wstring id;
    for (const auto octet : declared_id) {
        id += wchar_t(L'a' + (octet >> 4));
        id += wchar_t(L'a' + (octet & 15));
    }
    require(id == expected_id, "The package ID does not match the listing");
    const auto zip = bytes.subspan(12 + header_size);
    constexpr char context[] = "CRX3 SignedData";
    std::vector<BYTE> payload(context, context + sizeof(context));
    const auto size = signed_header.size();
    for (unsigned i = 0; i < 4; ++i) payload.push_back(BYTE(size >> (8 * i)));
    payload.insert(payload.end(), signed_header.begin(), signed_header.end());
    payload.insert(payload.end(), zip.begin(), zip.end());
    const auto digest = sha256(payload);
    Bytes developer_key;
    bool publisher{};
    for (const auto& proof : proofs) {
        verify_proof(proof.key, proof.signature, proof.rsa, digest);
        const auto hash = sha256(proof.key);
        if (hash == publisher_hash) publisher = true;
        if (std::equal(declared_id.begin(), declared_id.end(), hash.begin())) developer_key = proof.key;
    }
    require(publisher && !developer_key.empty(), "The package is missing a required Chrome Web Store proof");
    DWORD key_length{};
    const auto flags = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
    require(CryptBinaryToStringA(developer_key.data(), DWORD(developer_key.size()), flags, nullptr, &key_length),
        "Could not encode the extension key");
    std::string key(key_length, '\0');
    require(CryptBinaryToStringA(developer_key.data(), DWORD(developer_key.size()), flags, key.data(), &key_length),
        "Could not encode the extension key");
    key.resize(key_length);
    return {zip, std::move(key)};
}

std::wstring utf8(std::string_view input) {
    if (input.empty()) return {};
    const auto length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, input.data(), int(input.size()), nullptr, 0);
    require(length > 0, "The extension contains invalid UTF-8");
    std::wstring value(length, L'\0');
    require(MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, input.data(), int(input.size()),
        value.data(), length) == length, "The extension contains invalid UTF-8");
    return value;
}

bool reserved_component(std::wstring_view component) {
    auto stem = std::wstring(component.substr(0, component.find(L'.')));
    while (!stem.empty() && stem.back() == L' ') stem.pop_back();
    CharUpperBuffW(stem.data(), DWORD(stem.size()));
    if (stem == L"CON" || stem == L"PRN" || stem == L"AUX" || stem == L"NUL" ||
        stem == L"CONIN$" || stem == L"CONOUT$") return true;
    return stem.size() == 4 && (stem.starts_with(L"COM") || stem.starts_with(L"LPT")) &&
        std::wstring_view(L"0123456789¹²³").find(stem.back()) != std::wstring_view::npos;
}

std::filesystem::path zip_path(std::string_view name, bool directory) {
    if (directory && name.ends_with('/')) name.remove_suffix(1);
    require(!name.empty() && !name.ends_with('/'), "Invalid extension archive path");
    std::filesystem::path path;
    while (!name.empty()) {
        const auto separator = name.find('/');
        const auto component = utf8(name.substr(0, separator));
        require(!component.empty() && component.back() != L'.' && component.back() != L' ' &&
            component.find_first_of(L"\\:<>\"|?*") == std::wstring::npos &&
            std::none_of(component.begin(), component.end(), [](wchar_t c) { return c < 32; }) &&
            !reserved_component(component), "Invalid extension archive path");
        path /= component;
        if (separator == std::string_view::npos) break;
        name.remove_prefix(separator + 1);
    }
    return path;
}

void extract(Bytes bytes, const std::filesystem::path& folder) {
    struct Archive {
        mz_zip_archive reader{};
        ~Archive() { mz_zip_reader_end(&reader); }
    } zip;
    require(mz_zip_reader_init_mem(&zip.reader, bytes.data(), bytes.size(), 0), "Invalid extension ZIP");
    const auto count = mz_zip_reader_get_num_files(&zip.reader);
    require(count && count <= 20000, "Too many extension files");
    size_t unpacked{};
    for (mz_uint i = 0; i < count; ++i) {
        mz_zip_archive_file_stat item{};
        require(mz_zip_reader_file_stat(&zip.reader, i, &item) &&
            item.m_uncomp_size <= unpack_limit - unpacked, "The unpacked extension is too large");
        unpacked += size_t(item.m_uncomp_size);
        const auto length = mz_zip_reader_get_filename(&zip.reader, i, nullptr, 0);
        require(length > 1 && length <= 1024, "Invalid extension archive name");
        std::string name(length, '\0');
        require(mz_zip_reader_get_filename(&zip.reader, i, name.data(), length) == length,
            "Could not read an extension archive name");
        name.pop_back();
        const bool directory = mz_zip_reader_is_file_a_directory(&zip.reader, i) != 0;
        const auto relative = zip_path(name, directory);
        // Chromium reserves this signed-store metadata directory for packed extensions.
        if (_wcsicmp(relative.begin()->c_str(), L"_metadata") == 0) continue;
        const auto output = folder / relative;
        if (directory) { std::filesystem::create_directories(output); continue; }
        std::filesystem::create_directories(output.parent_path());
        std::vector<BYTE> data(std::max<size_t>(1, size_t(item.m_uncomp_size)));
        require(mz_zip_reader_extract_to_mem(&zip.reader, i, data.data(), size_t(item.m_uncomp_size), 0),
            "Could not unpack an extension file");
        HANDLE file = CreateFileW(output.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        require(file != INVALID_HANDLE_VALUE, "Could not create an extension file");
        const std::unique_ptr<void, decltype(&CloseHandle)> handle(file, CloseHandle);
        DWORD written{};
        require(WriteFile(file, data.data(), DWORD(item.m_uncomp_size), &written, nullptr) &&
            written == item.m_uncomp_size, "Could not write an extension file");
    }
}

std::wstring display(std::string_view input) {
    auto text = utf8(input);
    for (wchar_t& c : text)
        if (c < 32 || c == 127 || (c >= 0x202a && c <= 0x202e) || (c >= 0x2066 && c <= 0x2069)) c = L' ';
    if (text.size() > 90) text = text.substr(0, 90) + L"…";
    return text;
}

void prepare_manifest(StoreExtensionPackage& package, const std::string& key) {
    const auto filename = package.folder / L"manifest.json";
    require(std::filesystem::file_size(filename) <= 1024 * 1024, "The extension manifest is too large");
    std::ifstream input(filename, std::ios::binary);
    auto manifest = Json::parse(input);
    input.close();
    require(manifest.is_object() && manifest.value("manifest_version", 0) == 3, "Still supports Manifest V3 store extensions");
    auto name = manifest.at("name").get<std::string>();
    if (name.starts_with("__MSG_") && name.ends_with("__")) {
        const auto locale = manifest.value("default_locale", "");
        if (!locale.empty() && std::all_of(locale.begin(), locale.end(), [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
        })) {
            const auto messages = package.folder / L"_locales" / locale / L"messages.json";
            std::error_code error;
            if (std::filesystem::file_size(messages, error) <= 1024 * 1024 && !error) {
                std::ifstream translations(messages, std::ios::binary);
                const auto strings = Json::parse(translations);
                const auto message = strings.find(name.substr(6, name.size() - 8));
                if (message != strings.end()) name = message->value("message", name);
            }
        }
    }
    package.name = display(name);
    package.version = display(manifest.at("version").get<std::string>());
    std::vector<std::wstring> included;
    bool truncated{};
    const auto add_permissions = [&](const Json& owner, const char* field) {
        const auto entries = owner.find(field);
        if (entries == owner.end() || !entries->is_array()) return;
        for (const auto& item : *entries) {
            if (!item.is_string()) continue;
            auto value = display(item.get_ref<const std::string&>());
            if (std::find(included.begin(), included.end(), value) != included.end()) continue;
            if (package.permissions.size() + value.size() > 520) { truncated = true; return; }
            if (!package.permissions.empty()) package.permissions += L", ";
            package.permissions += value;
            included.push_back(std::move(value));
        }
    };
    add_permissions(manifest, "host_permissions");
    if (const auto scripts = manifest.find("content_scripts"); scripts != manifest.end() && scripts->is_array())
        for (const auto& script : *scripts)
            if (!truncated && script.is_object()) add_permissions(script, "matches");
    for (const auto* field : {"permissions", "optional_host_permissions", "optional_permissions"})
        if (!truncated) add_permissions(manifest, field);
    if (truncated) package.permissions += L", …";
    manifest["key"] = key;
    std::ofstream output(filename, std::ios::binary | std::ios::trunc);
    output << manifest.dump(2);
    output.close();
    require(bool(output), "Could not prepare the extension manifest");
}
}

StoreExtensionPackage::~StoreExtensionPackage() {
    if (keep || folder.empty()) return;
    std::error_code error;
    std::filesystem::remove_all(folder, error);
}

bool valid_chrome_store_id(std::wstring_view id) {
    return id.size() == 32 && std::all_of(id.begin(), id.end(), [](wchar_t c) { return c >= L'a' && c <= L'p'; });
}

std::wstring chrome_store_listing_id(std::wstring_view url) {
    constexpr std::wstring_view prefix = L"https://chromewebstore.google.com/detail/";
    if (!url.starts_with(prefix)) return {};
    auto path = url.substr(prefix.size());
    path = path.substr(0, path.find_first_of(L"?#"));
    if (path.ends_with(L'/')) path.remove_suffix(1);
    const auto delimiter = path.find(L'/');
    if (delimiter == 0) return {};
    if (delimiter != std::wstring_view::npos) path.remove_prefix(delimiter + 1);
    return valid_chrome_store_id(path) ? std::wstring(path) : std::wstring{};
}

namespace {
std::wstring decode_query_value(std::wstring_view encoded) {
    const auto hex = [](wchar_t ch) -> int {
        if (ch >= L'0' && ch <= L'9') return ch - L'0';
        if (ch >= L'a' && ch <= L'f') return ch - L'a' + 10;
        if (ch >= L'A' && ch <= L'F') return ch - L'A' + 10;
        return -1;
    };
    std::wstring decoded;
    decoded.reserve(encoded.size());
    for (size_t i = 0; i < encoded.size(); ++i) {
        auto ch = encoded[i];
        if (ch == L'%') {
            if (i + 2 >= encoded.size()) return {};
            const int a = hex(encoded[i + 1]), b = hex(encoded[i + 2]);
            if (a < 0 || b < 0) return {};
            ch = wchar_t(16 * a + b);
            i += 2;
        }
        if (ch == 0 || ch < 32 || ch == 127) return {};
        decoded += ch;
    }
    return decoded;
}
}

std::wstring chrome_store_id(std::wstring_view url) {
    if (auto direct = chrome_store_listing_id(url); !direct.empty()) return direct;
    // The public store can show a regional Google consent page before opening the listing.
    constexpr std::wstring_view consent = L"https://consent.google.com/m?";
    if (!url.starts_with(consent) || url.size() > 32768) return {};
    auto query = url.substr(consent.size());
    query = query.substr(0, query.find(L'#'));
    std::wstring id;
    bool found{};
    while (!query.empty()) {
        const auto separator = query.find(L'&');
        const auto parameter = query.substr(0, separator);
        if (parameter.starts_with(L"continue=")) {
            if (found) return {};
            found = true;
            id = chrome_store_listing_id(decode_query_value(parameter.substr(9)));
        }
        if (separator == std::wstring_view::npos) break;
        query.remove_prefix(separator + 1);
    }
    return id;
}

std::shared_ptr<StoreExtensionPackage> prepare_chrome_store_extension(
    const std::filesystem::path& root, const std::wstring& id, const std::wstring& runtime) {
    require(valid_chrome_store_id(id), "Invalid Chrome Web Store ID");
    const auto bytes = download(id, runtime);
    const auto verified = verify_crx(bytes, id);
    GUID unique{};
    wchar_t name[40]{};
    require(SUCCEEDED(CoCreateGuid(&unique)) && StringFromGUID2(unique, name, 40) > 0,
        "Could not prepare the extension folder");
    auto package = std::make_shared<StoreExtensionPackage>();
    const auto folder = root / id / name;
    std::filesystem::create_directories(folder.parent_path());
    require(std::filesystem::create_directory(folder), "Could not create the extension folder");
    package->folder = folder;
    extract(verified.zip, folder);
    prepare_manifest(*package, verified.key);
    return package;
}
}
