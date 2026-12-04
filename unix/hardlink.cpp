#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <openssl/evp.h>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;

// Вычисление SHA-256 хэша файла через EVP API (OpenSSL)
std::string compute_sha256(const fs::path& filepath) {
    std::ifstream file(filepath, std::ios::binary);
    if (!file) {
        throw std::runtime_error("Не удалось открыть файл: " + filepath.string());
    }

    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    if (!ctx) {
        throw std::runtime_error("Ошибка инициализации EVP_MD_CTX");
    }

    if (EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr) != 1) {
        EVP_MD_CTX_free(ctx);
        throw std::runtime_error("Ошибка EVP_DigestInit_ex");
    }

    std::vector<char> buffer(8192);
    while (file.read(buffer.data(), buffer.size()) || file.gcount() > 0) {
        if (EVP_DigestUpdate(ctx, buffer.data(), file.gcount()) != 1) {
            EVP_MD_CTX_free(ctx);
            throw std::runtime_error("Ошибка EVP_DigestUpdate");
        }
    }

    unsigned char hash[EVP_MAX_MD_SIZE];
    unsigned int hash_len = 0;
    if (EVP_DigestFinal_ex(ctx, hash, &hash_len) != 1) {
        EVP_MD_CTX_free(ctx);
        throw std::runtime_error("Ошибка EVP_DigestFinal_ex");
    }

    EVP_MD_CTX_free(ctx);

    std::ostringstream oss;
    oss << std::hex << std::setfill('0');
    for (unsigned int i = 0; i < hash_len; ++i) {
        oss << std::setw(2) << static_cast<unsigned int>(hash[i]);
    }
    return oss.str();
}

// Безопасная замена файла duplicate жёсткой ссылкой на original
void replace_with_hardlink(const fs::path& original, const fs::path& duplicate) {
    fs::path temp_link = duplicate;
    temp_link += ".tmp_hardlink";

    try {
        fs::create_hard_link(original, temp_link);
        fs::rename(temp_link, duplicate);
    } catch (...) {
        std::error_code ec;
        fs::remove(temp_link, ec);
        throw;
    }
}

int main(int argc, char* argv[]) {
    if (argc != 2) {
        std::cerr << "Использование: " << argv[0] << " <путь_к_каталогу>\n";
        return 1;
    }

    fs::path root_dir = argv[1];
    if (!fs::exists(root_dir) || !fs::is_directory(root_dir)) {
        std::cerr << "Ошибка: указанный путь не является существующим каталогом.\n";
        return 1;
    }

    // 1. Обход каталога и сбор списка обычных файлов
    std::vector<fs::path> files;
    try {
        for (const auto& entry : fs::recursive_directory_iterator(
                 root_dir, fs::directory_options::skip_permission_denied)) {
            if (!entry.is_symlink() && entry.is_regular_file()) {
                files.push_back(entry.path());
            }
        }
    } catch (const fs::filesystem_error& e) {
        std::cerr << "Ошибка обхода каталога: " << e.what() << "\n";
        return 1;
    }

    std::cout << "Найдено файлов: " << files.size() << "\n";

    // 2. Вычисление SHA-256 и 3. Замена дубликатов на жёсткие ссылки
    std::unordered_map<std::string, fs::path> hash_to_original;
    size_t linked_count = 0;

    for (const auto& file_path : files) {  
        try {
            std::string hash = compute_sha256(file_path);

            auto it = hash_to_original.find(hash);
            if (it == hash_to_original.end()) {
                hash_to_original[hash] = file_path;
            } else {
                const fs::path& original_path = it->second;

                if (fs::equivalent(original_path, file_path)) {
                    continue;
                }

                replace_with_hardlink(original_path, file_path);
                ++linked_count;
                std::cout << "[LINK] " << file_path << " -> " << original_path << "\n";
            }
        } catch (const std::exception& e) {
            std::cerr << "Пропуск " << file_path << ": " << e.what() << "\n";
        }
    }

    std::cout << "Готово. Заменено дубликатов на жёсткие ссылки: " << linked_count << "\n";
    return 0;
}