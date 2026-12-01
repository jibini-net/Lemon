#include "resource.h"

namespace lemon
{
    std::string read_file(std::string path, bool aggregate, std::function<void(std::string)> per_line)
    {
        std::string line, build = "";
        std::ifstream input(path);

        if (input.is_open())
        {
            while (getline(input, line))
            {
                if (aggregate)
                    build += line + "\n";
                per_line(line);
            }

            input.close();
            
            return build;
        } else
            throw std::runtime_error("Could not open requested file ('" + path + "')");
    }

    std::string read_file_binary(const std::string& path)
    {
        std::ifstream input(path, std::ios::binary | std::ios::ate);

        if (!input.is_open())
            throw std::runtime_error("Could not open requested file ('" + path + "')");

        std::streamoff size = input.tellg();
        input.seekg(0);

        std::string build((size_t) size, '\0');
        input.read(build.data(), size);
        build.resize((size_t) input.gcount());

        return build;
    }
}
