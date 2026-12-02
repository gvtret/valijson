#pragma once

#include <iostream>
#include <string>

#include <yaml.h>

#include <valijson/adapters/libyaml_adapter.hpp>

namespace valijson {
namespace utils {

inline bool loadDocument(const std::string &path, libyaml::Node &document)
{
    try {
        document = libyaml::loadFile(path);
        return true;
    } catch (const std::exception &ex) {
        std::cerr << "libyaml failed to load the document '" << path << "': " << ex.what() << std::endl;
        return false;
    }
}

} // namespace utils
} // namespace valijson
