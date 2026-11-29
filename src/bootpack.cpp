#include "cx7000/boot_image.hpp"

#include <iostream>
#include <stdexcept>

int main(int argc, char** argv)
{
    namespace fs = std::filesystem;
    using namespace cx7000;
    try {
        if (argc != 4) {
            std::cerr << "Usage: cx7000-bootpack BASE/Port_851.app MAIN.bin OUTPUT_DIRECTORY\n";
            return 2;
        }
        const fs::path reference(argv[1]);
        const auto pair = pack_boot_code({read_local_boot_file(reference),
                                         read_local_boot_file(fs::path(reference).replace_extension(".crc"))},
                                        read_local_boot_file(argv[2]));
        const fs::path output(argv[3]);
        if (!fs::create_directory(output)) throw std::runtime_error("Select a new output directory");
        write_local_boot_file(output / "Port_851.app", pair.app);
        write_local_boot_file(output / "Port_851.crc", pair.crc);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
