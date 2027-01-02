// Exercise the actual archive readers without starting the game or a server.
#include "../../src/mod/mod_download.cpp"

namespace bc::Mod {
void SetModFoldersOff(std::vector<std::string>) {}
void SetServerPackFolders(std::vector<std::string>) {}
}

int main(int argc, char** argv) {
    if (argc != 4) return 2;
    bc::Mod::Problem problem;
    std::vector<std::string> folders;
    const bool ok = bc::Mod::ExtractArchive(std::filesystem::u8path(argv[1]), std::filesystem::u8path(argv[2]), problem, folders);
    if (ok != (std::string(argv[3]) == "ok")) {
        std::fprintf(stderr, "unexpected extraction result: %s\n", problem.note.c_str());
        return 1;
    }
    return 0;
}
