#include "../tools/catalog_tool.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;
using J = nlohmann::json;
namespace tool = nh::catalog_tool;
namespace {
int checks{};
void check(bool ok, const char* message) {
    ++checks;
    if (!ok)
        throw std::runtime_error(message);
}
std::string read(const fs::path& path) { return tool::io::read(path, 2 * 1024 * 1024); }
void write(const fs::path& path, const std::string& bytes) {
    std::ofstream stream(path, std::ios::binary);
    stream.write(bytes.data(), bytes.size());
    check(bool(stream), "test write failed");
}
struct Temp {
    fs::path root;
    Temp() {
        const auto* env = std::getenv("MYGIT_TESTS_DIR");
        check(env && *env, "MYGIT_TESTS_DIR required");
        fs::create_directories(env);
        auto pattern = (fs::path(env) / "catalog-tool-XXXXXX").string();
        check(mkdtemp(pattern.data()) != nullptr, "mkdtemp failed");
        root = fs::canonical(pattern);
    }
    ~Temp() { std::error_code ec; fs::remove_all(root, ec); }
};
struct Result {
    int code;
    std::string out, error;
};
Result invoke(const std::vector<std::string>& args) {
    std::ostringstream out, error;
    auto code = tool::run(args, out, error);
    return {code, out.str(), error.str()};
}
void rejects(const std::vector<std::string>& args, const char* message) {
    const auto result = invoke(args);
    check(result.code != 0 && result.out.empty() && !result.error.empty(), message);
}
} // namespace
int main(int argc, char** argv) {
    try {
        Temp temp;
        const fs::path source = argc > 1 ? fs::path(argv[1]) : fs::path(NH_CATALOG_DIR);
        const auto bundled = source / "sample-catalog.json";
        const auto sample = read(bundled);
        auto json = J::parse(sample);
        const auto time = json.at("issuedAt").get<std::string>();
        const auto catalog = (temp.root / "catalog.json").string();
        const auto privateKey = (temp.root / "private.pem").string();
        const auto publicKey = (temp.root / "public.pem").string();
        const auto signature = (temp.root / "catalog.sig").string();
        write(catalog, sample);
        auto verify = std::vector<std::string>{"verify", "--catalog", catalog, "--signature", signature,
                                               "--public-key", publicKey, "--now", time};
        auto signing = std::vector<std::string>{"sign", "--catalog", catalog, "--private-key", privateKey,
                                                "--output", signature, "--now", time};
        auto keygen = std::vector<std::string>{"keygen", "--local-test", "--private-key", privateKey,
                                               "--public-key", publicKey};
        rejects({"keygen", "--private-key", privateKey, "--public-key", publicKey}, "test-key acknowledgement");
        check(invoke(keygen).code == 0, "local keygen");
        struct stat st{};
        check(lstat(privateKey.c_str(), &st) == 0 && (st.st_mode & 0777) == 0600, "private mode 0600");
        const auto privateBytes = read(privateKey);
        rejects(keygen, "keygen overwrite denied");
        check(read(privateKey) == privateBytes, "keygen preserves original key");
        check(invoke(signing).code == 0 && read(signature).size() == 64, "raw Ed25519 signature");
        const auto signedBytes = read(signature);
        rejects(signing, "signature overwrite denied");
        check(invoke(verify).code == 0, "external-key verification");
        const auto verified = J::parse(invoke(verify).out);
        check(verified.at("trust") == "external-tool-only", "external key is tool-only");
        auto embedded = std::vector<std::string>{"verify", "--catalog", bundled.string(), "--signature",
            (source / "sample-catalog.json.sig").string(), "--now", time};
        check(invoke(embedded).code == 0, "embedded key verifies unchanged sample");
        auto distributionKey = embedded;
        distributionKey.insert(distributionKey.end(), {"--public-key", (source / "signing-public.pem").string()});
        check(invoke(distributionKey).code == 0, "distributed public PEM verifies the bundled signature");
        embedded[2] = catalog;
        embedded[4] = signature;
        rejects(embedded, "local signing key cannot replace embedded trust");
        auto secondSign = signing;
        secondSign[6] = (temp.root / "second.sig").string();
        check(invoke(secondSign).code == 0 && read(secondSign[6]) == signedBytes,
              "signing deterministic for exact bytes");
        write(catalog, sample + "\n");
        rejects(verify, "whitespace tamper rejected");
        write(catalog, sample);
        write(signature, signedBytes.substr(0, 63));
        rejects(verify, "short signature rejected");
        write(signature, signedBytes + "x");
        rejects(verify, "oversized signature rejected");
        write(signature, signedBytes);
        auto expired = verify;
        expired.back() = json.at("expiresAt").get<std::string>();
        rejects(expired, "expiry enforced");
        auto invalidTime = verify;
        invalidTime.back() = "2026-02-30T00:00:00Z";
        rejects(invalidTime, "impossible date rejected");
        invalidTime.back() = "2026-12-11T24:00:00Z";
        rejects(invalidTime, "invalid hour rejected");
        invalidTime.back() = "9999-12-11T00:00:00Z";
        rejects(invalidTime, "extreme time rejected without native-clock overflow");
        auto malformed = json;
        malformed["command"] = "arbitrary";
        write(catalog, malformed.dump());
        secondSign[6] = (temp.root / "invalid.sig").string();
        rejects(secondSign, "shared validator rejects unknown execution field");
        check(!fs::exists(secondSign[6]), "invalid catalog creates no signature");
        write(catalog, sample.substr(0, sample.find('{') + 1) + "\"catalogVersion\":999," +
                           sample.substr(sample.find('{') + 1));
        rejects(secondSign, "duplicate key rejected");
        write(catalog, sample);
        const auto newPath = (temp.root / "new.json").string();
        auto updated = json;
        updated["catalogVersion"] = json.at("catalogVersion").get<unsigned>() + 1;
        updated["apps"][0]["artifacts"][0]["sha256"] = std::string(64, '1');
        updated["apps"][0]["nameEn"] = "Review change";
        write(newPath, updated.dump(2) + "\n");
        const auto diff = std::vector<std::string>{"diff", "--old", catalog, "--new", newPath, "--now", time};
        const auto result = invoke(diff);
        check(result.code == 0 && result.out == invoke(diff).out, "deterministic diff");
        const auto changes = J::parse(result.out);
        check(changes.at("authenticated") == false && changes.at("changes").size() == 3,
              "diff includes metadata, application, artifact changes");
        check(result.out.find("/apps/") != std::string::npos && result.out.find("/sha256") != std::string::npos,
              "diff identifies app and artifact field");
        auto reordered = json;
        std::reverse(reordered["apps"].begin(), reordered["apps"].end());
        for (auto& app : reordered["apps"])
            std::reverse(app["artifacts"].begin(), app["artifacts"].end());
        write(newPath, reordered.dump());
        check(J::parse(invoke(diff).out).at("changes").empty(), "identity-based diff ignores array reordering");
        write(newPath, malformed.dump());
        rejects(diff, "diff uses strict core validation");
        auto insecureSign = secondSign;
        chmod(privateKey.c_str(), 0644);
        rejects(insecureSign, "insecure private mode rejected");
        chmod(privateKey.c_str(), 0600);
        const auto hardlink = temp.root / "hardlink.pem";
        fs::create_hard_link(privateKey, hardlink);
        rejects(insecureSign, "hard-linked private key rejected");
        fs::remove(hardlink);
        const auto symlink = temp.root / "key-link.pem";
        fs::create_symlink(privateKey, symlink);
        insecureSign[4] = symlink.string();
        rejects(insecureSign, "private symlink rejected");
        const auto dirlink = temp.root / "dir-link";
        fs::create_directory_symlink(temp.root, dirlink);
        insecureSign[4] = (dirlink / "private.pem").string();
        rejects(insecureSign, "symlink ancestor rejected");
        insecureSign[4] = privateKey;
        insecureSign[6] = (temp.root / "output-link.sig").string();
        fs::create_symlink(signature, insecureSign[6]);
        rejects(insecureSign, "output symlink rejected");
        check(read(signature) == signedBytes, "symlink target preserved");
        auto unsafeParent = temp.root / "unsafe";
        fs::create_directory(unsafeParent);
        chmod(unsafeParent.c_str(), 0755);
        rejects({"keygen", "--local-test", "--private-key", (unsafeParent / "key.pem").string(),
                 "--public-key", (unsafeParent / "pub.pem").string()}, "private parent mode enforced");
        auto repository = temp.root / "repository";
        fs::create_directory(repository);
        chmod(repository.c_str(), 0700);
        fs::create_directory(repository / ".git");
        rejects({"keygen", "--local-test", "--private-key", (repository / "key.pem").string(),
                 "--public-key", (repository / "pub.pem").string()}, "no private keys inside repository");
        rejects({"verify", "--catalog", catalog, "--catalog", catalog}, "duplicate options rejected");
        rejects({"sign", "--output"}, "missing option value rejected");
        rejects({"verify", "--url", "https://example.org"}, "network option rejected");
        check(invoke({"--help"}).code == 0, "help succeeds");
        check(read(bundled) == sample, "sample bytes unchanged");
        check(!fs::exists(temp.root / "catalog-state.json") && !fs::exists(temp.root / "catalog.lock"),
              "offline tool never creates runtime antirollback state");
        std::cout << checks << " catalog tool checks passed\n";
        return 0;
    } catch (const std::exception& exception) {
        std::cerr << exception.what() << '\n';
        return 1;
    }
}
