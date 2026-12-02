/**
 * @file
 *
 * @brief   Adapter implementation for the libyaml parser library.
 *
 * Include this file in your program to enable support for libyaml.
 *
 * This file defines the following classes (not in this order):
 *  - LibyamlAdapter
 *  - LibyamlArray
 *  - LibyamlArrayValueIterator
 *  - LibyamlFrozenValue
 *  - LibyamlCppObject
 *  - LibyamlCppObjectMember
 *  - LibyamlCppObjectMemberIterator
 *  - LibyamlValue
 *
 * libyaml is a stream (event based) API without a document model, so this
 * adapter also provides a minimal immutable DOM (libyaml::Node) built from
 * libyaml events. The DOM supports aliases (anchors) but not merge keys
 * ("<<"), which are rejected with an exception.
 */

#pragma once

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <yaml.h>

namespace valijson {
namespace adapters {
class LibyamlArray;
class LibyamlCppObject;
} // namespace adapters
} // namespace valijson

namespace libyaml {

#ifdef VALIJSON_USE_EXCEPTIONS
[[noreturn]] inline void throwError(const std::string &message)
{
    throw std::runtime_error(message);
}
#else
[[noreturn]] inline void throwError(const std::string &message)
{
    std::cerr << message << std::endl;
    abort();
}
#endif

namespace detail {

/// YAML 1.1 boolean literals (the set accepted by yaml-cpp).
inline bool parseBool(const std::string &value, bool &result)
{
    if (value == "y" || value == "Y" || value == "yes" || value == "Yes" || value == "YES" ||
        value == "true" || value == "True" || value == "TRUE" ||
        value == "on" || value == "On" || value == "ON") {
        result = true;
        return true;
    }
    if (value == "n" || value == "N" || value == "no" || value == "No" || value == "NO" ||
        value == "false" || value == "False" || value == "FALSE" ||
        value == "off" || value == "Off" || value == "OFF") {
        result = false;
        return true;
    }
    return false;
}

/// Parse a YAML 1.1 integer (decimal, 0x hex, 0 octal, 0b binary).
inline bool parseInteger(const std::string &value, int64_t &result)
{
    if (value.empty()) {
        return false;
    }
    std::string body = value;
    bool negative = false;
    size_t start = 0;
    if (body[0] == '+' || body[0] == '-') {
        negative = body[0] == '-';
        start = 1;
    }
    if (start >= body.size()) {
        return false;
    }
    int base = 10;
    if (body.size() >= start + 2 && body[start] == '0' &&
        (body[start + 1] == 'x' || body[start + 1] == 'X')) {
        base = 16;
        start += 2;
    } else if (body.size() >= start + 2 && body[start] == '0' &&
               (body[start + 1] == 'b' || body[start + 1] == 'B')) {
        base = 2;
        start += 2;
    } else if (body[start] == '0' && body.size() > start + 1) {
        base = 8;
        start += 1;
    }
    body = body.substr(start);
    if (body.empty()) {
        return false;
    }
    for (size_t i = 0; i < body.size(); ++i) {
        const char c = body[i];
        const bool ok = (c >= '0' && c <= '9') ||
                        (base == 16 && ((c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')));
        if (!ok) {
            return false;
        }
    }
    errno = 0;
    char *end = nullptr;
    const long long parsed = strtoll(body.c_str(), &end, base);
    if (errno == ERANGE || end != body.c_str() + body.size()) {
        return false;
    }
    result = negative ? -static_cast<int64_t>(parsed) : static_cast<int64_t>(parsed);
    return true;
}

/// Parse a YAML 1.1 float, including the .inf/.nan family.
/// Rejects leading-dot forms (".5") and hex-floats ("0x1p3") to match
/// yaml-cpp behaviour; only decimal digits with an optional single dot
/// and exponent are accepted.
inline bool parseNumber(const std::string &value, double &result)
{
    if (value.empty()) {
        return false;
    }
    std::string body = value;
    bool negative = false;
    if (body[0] == '+' || body[0] == '-') {
        negative = body[0] == '-';
        body = body.substr(1);
    }
    if (body == ".inf" || body == ".Inf" || body == ".INF") {
        result = negative ? -HUGE_VAL : HUGE_VAL;
        return true;
    }
    if (body == ".nan" || body == ".NaN" || body == ".NAN") {
        result = NAN;
        return true;
    }
    if (body.empty()) {
        return false;
    }
    // Reject leading dot (".5") and hex-float / hex-int prefixes.
    if (body[0] == '.') {
        return false;
    }
    if (body.size() >= 2 && body[0] == '0' &&
        (body[1] == 'x' || body[1] == 'X')) {
        return false;
    }
    bool hasDot = false;
    bool hasExp = false;
    bool hasDigit = false;
    for (size_t i = 0; i < body.size(); ++i) {
        const char c = body[i];
        if (c >= '0' && c <= '9') {
            hasDigit = true;
            continue;
        }
        if (c == '.' && !hasDot && !hasExp) {
            hasDot = true;
            continue;
        }
        if ((c == 'e' || c == 'E') && hasDigit && !hasExp) {
            hasExp = true;
            if (i + 1 < body.size() && (body[i + 1] == '+' || body[i + 1] == '-')) {
                ++i;
            }
            continue;
        }
        return false;
    }
    if (!hasDigit) {
        return false;
    }
    errno = 0;
    char *end = nullptr;
    const double parsed = strtod(body.c_str(), &end);
    if (end != body.c_str() + body.size()) {
        return false;
    }
    result = negative ? -parsed : parsed;
    return true;
}

} // namespace detail

/**
 * @brief  Minimal immutable YAML document node built on top of libyaml events.
 *
 * The API mirrors the subset of yaml-cpp used by the project: IsMap(),
 * IsSequence(), IsScalar(), IsNull(), IsDefined(), Scalar(), size(),
 * operator[] and map iteration with first/second Nodes.
 */
class Node
{
  public:
    /// Construct an undefined node (like a yaml-cpp zombie node).
    Node() {}

    bool isDefined() const
    {
        return m_impl != nullptr;
    }

    bool isNull() const
    {
        return type() == Impl::kNull;
    }

    bool isScalar() const
    {
        return type() == Impl::kScalar;
    }

    bool isSequence() const
    {
        return type() == Impl::kSequence;
    }

    bool isMap() const
    {
        return type() == Impl::kMap;
    }

    // yaml-cpp style aliases (the ported code mirrors yaml-cpp naming)
    bool IsDefined() const { return isDefined(); }
    bool IsNull() const { return isNull(); }
    bool IsScalar() const { return isScalar(); }
    bool IsSequence() const { return isSequence(); }
    bool IsMap() const { return isMap(); }
    const std::string &Scalar() const { return scalar(); }

    /// Raw scalar text; empty for null and undefined nodes.
    const std::string &scalar() const
    {
        static const std::string empty;
        return m_impl ? m_impl->scalar : empty;
    }

    /// Number of sequence elements or map entries; zero otherwise.
    size_t size() const
    {
        if (!m_impl) {
            return 0;
        }
        if (m_impl->type == Impl::kSequence) {
            return m_impl->seq.size();
        }
        if (m_impl->type == Impl::kMap) {
            return m_impl->map.size();
        }
        return 0;
    }

    /// Map lookup by key; an undefined node if this is not a map or the key
    /// is absent.
    Node operator[](const std::string &key) const
    {
        if (m_impl && m_impl->type == Impl::kMap) {
            for (size_t i = 0; i < m_impl->map.size(); ++i) {
                if (m_impl->map[i].first == key) {
                    return m_impl->map[i].second;
                }
            }
        }
        return Node();
    }

    /// Sequence lookup by index; an undefined node for anything else.
    Node operator[](size_t index) const
    {
        if (m_impl && m_impl->type == Impl::kSequence && index < m_impl->seq.size()) {
            return m_impl->seq[index];
        }
        return Node();
    }

    /// Map entry yielded by iteration; first/second mirror yaml-cpp.
    /// Defined after the Node class (needs the complete type).
    struct MapEntry;
    class MapIterator;

    typedef MapIterator const_iterator;

    /// Iterate over map entries; other node kinds iterate as empty ranges.
    const_iterator begin() const;
    const_iterator end() const;

  private:
    friend class DocumentBuilder;
    friend class valijson::adapters::LibyamlArray;
    friend class valijson::adapters::LibyamlCppObject;

    struct Impl
    {
        enum Type
        {
            kUndefined,
            kNull,
            kScalar,
            kSequence,
            kMap
        };

        explicit Impl(Type t)
            : type(t)
        {
        }

        Type type;
        std::string scalar;
        std::vector<Node> seq;
        std::vector<std::pair<std::string, Node>> map;
    };

    Impl::Type type() const
    {
        return m_impl ? m_impl->type : Impl::kUndefined;
    }

    /// Scalar node used for map keys during iteration.
    static Node scalarNode(const std::string &key)
    {
        Node node;
        node.m_impl.reset(new Impl(Impl::kScalar));
        node.m_impl->scalar = key;
        return node;
    }

    std::shared_ptr<Impl> m_impl;
};

/// Map entry yielded by Node map iteration; first/second mirror yaml-cpp.
struct Node::MapEntry
{
    Node first;
    Node second;
};

/// Forward iterator over map entries of a node.
class Node::MapIterator
{
  public:
    typedef std::ptrdiff_t difference_type;
    typedef std::forward_iterator_tag iterator_category;
    typedef MapEntry value_type;
    typedef MapEntry *pointer;
    typedef MapEntry &reference;

    MapIterator()
        : m_map(nullptr)
        , m_pos(0)
        , m_end(0)
    {
    }

    explicit MapIterator(const std::vector<std::pair<std::string, Node>> *map, size_t pos, size_t end)
        : m_map(map)
        , m_pos(pos)
        , m_end(end)
    {
    }

    MapEntry operator*() const
    {
        MapEntry entry;
        if (m_map) {
            entry.first = Node::scalarNode((*m_map)[m_pos].first);
            entry.second = (*m_map)[m_pos].second;
        }
        return entry;
    }

    MapIterator &operator++()
    {
        if (m_pos < m_end) {
            ++m_pos;
        }
        return *this;
    }

    MapIterator operator++(int)
    {
        MapIterator tmp(*this);
        ++(*this);
        return tmp;
    }

    bool operator==(const MapIterator &other) const
    {
        return m_map == other.m_map && m_pos == other.m_pos;
    }

    bool operator!=(const MapIterator &other) const
    {
        return !(*this == other);
    }

  private:
    const std::vector<std::pair<std::string, Node>> *m_map;
    size_t m_pos;
    size_t m_end;
};

inline Node::const_iterator Node::begin() const
{
    return m_impl && m_impl->type == Impl::kMap ? const_iterator(&m_impl->map, 0, m_impl->map.size())
                                                : const_iterator();
}

inline Node::const_iterator Node::end() const
{
    return m_impl && m_impl->type == Impl::kMap
               ? const_iterator(&m_impl->map, m_impl->map.size(), m_impl->map.size())
               : const_iterator();
}

/**
 * @brief  Builds Node trees from libyaml events.
 *
 * Plain scalars are resolved against the YAML 1.1 null definition; quoted
 * scalars stay strings. Anchors are supported, merge keys ("<<") are not.
 * Each builder instance parses one stream, keeping its own anchor table.
 */
class DocumentBuilder
{
  public:
    /// Parse all documents contained in a YAML stream.
    std::vector<Node> parse(const char *data, size_t size, const std::string &source)
    {
        yaml_parser_t parser;
        if (!yaml_parser_initialize(&parser)) {
            throwError("libyaml: parser initialization failed");
        }
        yaml_parser_set_input_string(&parser, reinterpret_cast<const unsigned char *>(data),
                                     (unsigned int)size);
        try {
            std::vector<Node> documents;
            yaml_event_t event;
            next(parser, event, source);
            if (event.type != YAML_STREAM_START_EVENT) {
                yaml_event_delete(&event);
                throwError("libyaml: expected stream start in " + source);
            }
            yaml_event_delete(&event);
            for (;;) {
                next(parser, event, source);
                if (event.type == YAML_STREAM_END_EVENT) {
                    yaml_event_delete(&event);
                    break;
                }
                if (event.type != YAML_DOCUMENT_START_EVENT) {
                    yaml_event_delete(&event);
                    throwError("libyaml: expected document start in " + source);
                }
                yaml_event_delete(&event);
                next(parser, event, source);
                documents.push_back(parseNode(parser, event, source));
                next(parser, event, source);
                if (event.type != YAML_DOCUMENT_END_EVENT) {
                    yaml_event_delete(&event);
                    throwError("libyaml: expected document end in " + source);
                }
                yaml_event_delete(&event);
            }
            yaml_parser_delete(&parser);
            return documents;
        } catch (...) {
            yaml_parser_delete(&parser);
            throw;
        }
    }

  private:
    void next(yaml_parser_t &parser, yaml_event_t &event, const std::string &source)
    {
        if (!yaml_parser_parse(&parser, &event)) {
            throwError("libyaml: error at line " + number(parser.problem_mark.line + 1) + ", column " +
                       number(parser.problem_mark.column + 1) + ": " +
                       (parser.problem ? parser.problem : "parse error") + " (" + source + ")");
        }
    }

    static std::string number(long value)
    {
        char buf[32];
        snprintf(buf, sizeof(buf), "%ld", value);
        return buf;
    }

    Node parseNode(yaml_parser_t &parser, yaml_event_t &event, const std::string &source)
    {
        switch (event.type) {
            case YAML_ALIAS_EVENT: {
                const std::string anchor = text(event.data.alias.anchor);
                yaml_event_delete(&event);
                std::map<std::string, Node>::const_iterator it = m_anchors.find(anchor);
                if (it == m_anchors.end()) {
                    throwError("libyaml: unknown anchor '" + anchor + "' in " + source);
                }
                return it->second;
            }
            case YAML_SCALAR_EVENT: {
                const std::string anchor = text(event.data.scalar.anchor);
                const std::string tag = text(event.data.scalar.tag);
                const std::string value = text(event.data.scalar.value);
                const bool plain = event.data.scalar.style == YAML_PLAIN_SCALAR_STYLE;
                yaml_event_delete(&event);
                Node node = makeScalar(value, plain, tag);
                if (!anchor.empty()) {
                    m_anchors[anchor] = node;
                }
                return node;
            }
            case YAML_SEQUENCE_START_EVENT: {
                const std::string anchor = text(event.data.sequence_start.anchor);
                yaml_event_delete(&event);
                std::vector<Node> items;
                yaml_event_t child;
                for (;;) {
                    next(parser, child, source);
                    if (child.type == YAML_SEQUENCE_END_EVENT) {
                        yaml_event_delete(&child);
                        break;
                    }
                    items.push_back(parseNode(parser, child, source));
                }
                Node node;
                node.m_impl.reset(new Node::Impl(Node::Impl::kSequence));
                node.m_impl->seq = items;
                if (!anchor.empty()) {
                    m_anchors[anchor] = node;
                }
                return node;
            }
            case YAML_MAPPING_START_EVENT: {
                const std::string anchor = text(event.data.mapping_start.anchor);
                yaml_event_delete(&event);
                std::vector<std::pair<std::string, Node>> entries;
                yaml_event_t child;
                for (;;) {
                    next(parser, child, source);
                    if (child.type == YAML_MAPPING_END_EVENT) {
                        yaml_event_delete(&child);
                        break;
                    }
                    Node key = parseNode(parser, child, source);
                    if (!key.isScalar()) {
                        throwError("libyaml: mapping keys must be scalars in " + source);
                    }
                    if (key.scalar() == "<<") {
                        throwError("libyaml: merge keys ('<<') are not supported in " + source);
                    }
                    next(parser, child, source);
                    Node value = parseNode(parser, child, source);
                    entries.push_back(std::make_pair(key.scalar(), value));
                }
                Node node;
                node.m_impl.reset(new Node::Impl(Node::Impl::kMap));
                node.m_impl->map = entries;
                if (!anchor.empty()) {
                    m_anchors[anchor] = node;
                }
                return node;
            }
            default:
                yaml_event_delete(&event);
                throwError("libyaml: unexpected event in " + source);
        }
    }

    static Node makeScalar(const std::string &value, bool plain, const std::string &tag)
    {
        Node node;
        // Explicit !!str tag forces string semantics regardless of content.
        // !!str forces string semantics; other explicit tags are left to the
        // schema layer (int/bool scalars keep their raw text).
        const bool forcedString = tag == "!!str" || tag == "tag:yaml.org,2002:str";
        if (!forcedString && plain && (value.empty() || value == "~" || value == "null" || value == "Null" ||
                      value == "NULL")) {
            node.m_impl.reset(new Node::Impl(Node::Impl::kNull));
        } else {
            node.m_impl.reset(new Node::Impl(Node::Impl::kScalar));
            node.m_impl->scalar = value;
        }
        return node;
    }

    static std::string text(const unsigned char *anchor)
    {
        return anchor ? std::string(reinterpret_cast<const char *>(anchor)) : std::string();
    }

    std::map<std::string, Node> m_anchors;
};

/// Parse all documents from a string.
inline std::vector<Node> loadAll(const std::string &data)
{
    DocumentBuilder builder;
    return builder.parse(data.data(), data.size(), "<string>");
}

/// Parse a single document from a file; throws unless exactly one document.
inline Node loadFile(const std::string &path)
{
    FILE *file = fopen(path.c_str(), "rb");
    if (!file) {
        throwError("libyaml: cannot open file '" + path + "'");
    }
    std::string data;
    char buffer[8192];
    size_t read;
    while ((read = fread(buffer, 1, sizeof(buffer), file)) > 0) {
        data.append(buffer, read);
    }
    const bool failed = ferror(file) != 0;
    fclose(file);
    if (failed) {
        throwError("libyaml: read error on '" + path + "'");
    }
    std::vector<Node> documents = loadAll(data);
    if (documents.size() != 1) {
        throwError("libyaml: expected one document in '" + path + "'");
    }
    return documents.front();
}

} // namespace libyaml

namespace valijson {
namespace adapters {

class LibyamlAdapter;
class LibyamlArrayValueIterator;
class LibyamlCppObjectMemberIterator;

typedef std::pair<std::string, LibyamlAdapter> LibyamlCppObjectMember;

/**
 * @brief  Light weight wrapper for a libyaml DOM array value.
 */
class LibyamlArray
{
  public:
    typedef LibyamlArrayValueIterator const_iterator;
    typedef LibyamlArrayValueIterator iterator;

    /// Construct a LibyamlArray referencing an undefined node.
    LibyamlArray() {}

    /**
     * @brief   Construct a LibyamlArray referencing a specific node.
     *
     * @param   value  reference to a libyaml DOM node
     *
     * @throws  std::runtime_error if the value is not an array.
     */
    explicit LibyamlArray(const libyaml::Node &value) : m_value(value)
    {
        if (!value.isSequence()) {
            throwRuntimeError("Value is not an array.");
        }
    }

    LibyamlArrayValueIterator begin() const;

    LibyamlArrayValueIterator end() const;

    /// Return the number of elements in the array
    size_t size() const
    {
        return m_value.size();
    }

  private:
    /// Reference to the contained value
    libyaml::Node m_value;
};

/**
 * @brief  Light weight wrapper for a libyaml DOM object.
 */
class LibyamlCppObject
{
  public:
    typedef LibyamlCppObjectMemberIterator const_iterator;
    typedef LibyamlCppObjectMemberIterator iterator;

    /// Construct a LibyamlCppObject referencing an undefined node.
    LibyamlCppObject() {}

    /**
     * @brief   Construct a LibyamlCppObject referencing a specific node.
     *
     * @param   value  reference to a libyaml DOM node
     *
     * @throws  std::runtime_error if the value is not an object.
     */
    explicit LibyamlCppObject(const libyaml::Node &value) : m_value(value)
    {
        if (!value.isMap()) {
            throwRuntimeError("Value is not an object.");
        }
    }

    LibyamlCppObjectMemberIterator begin() const;

    LibyamlCppObjectMemberIterator end() const;

    /**
     * @brief   Return an iterator for the object member with the specified
     *          property name.
     *
     * If an object member with the specified name does not exist, the iterator
     * returned will be the same as the iterator returned by the end() function.
     *
     * @param   propertyName  property name to search for
     */
    LibyamlCppObjectMemberIterator find(const std::string &propertyName) const;

    /// Returns the number of members belonging to this object.
    size_t size() const
    {
        return m_value.size();
    }

  private:
    /// Reference to the contained object
    libyaml::Node m_value;
};

/**
 * @brief   Stores an independent copy of a libyaml DOM value.
 *
 * The DOM is immutable and reference counted, so copying a node shares its
 * contents while staying independent of the original document object.
 *
 * @see FrozenValue
 */
class LibyamlFrozenValue : public FrozenValue
{
  public:
    /**
     * @brief  Make a copy of a libyaml DOM value
     *
     * @param  source  the libyaml DOM value to be copied
     */
    explicit LibyamlFrozenValue(libyaml::Node source) : m_value(source) {}

    FrozenValue *clone() const override
    {
        return new LibyamlFrozenValue(m_value);
    }

    bool equalTo(const Adapter &other, bool strict) const override;

  private:
    /// Stored libyaml DOM value
    libyaml::Node m_value;
};

/**
 * @brief   Light weight wrapper for a libyaml DOM value.
 *
 * This class is passed as an argument to the BasicAdapter template class,
 * and is used to provide access to a libyaml DOM value. This class is
 * responsible for the mechanics of actually reading a libyaml DOM value,
 * whereas the BasicAdapter class is responsible for the semantics of type
 * comparisons and conversions.
 *
 * @see BasicAdapter
 */
class LibyamlValue
{
  public:
    /// Construct a wrapper for an undefined node
    LibyamlValue() {}

    /// Construct a wrapper for a specific libyaml DOM value
    LibyamlValue(const libyaml::Node &value) : m_value(value) {}

    /**
     * @brief   Create a new LibyamlFrozenValue instance that contains the
     *          value referenced by this LibyamlValue instance.
     *
     * @returns pointer to a new LibyamlFrozenValue instance, belonging to
     * the caller.
     */
    FrozenValue *freeze() const
    {
        return new LibyamlFrozenValue(m_value);
    }

    /**
     * @brief   Optionally return a LibyamlArray instance.
     *
     * If the referenced value is an array, this function will return a
     * valijson::internal::optional containing a LibyamlArray instance
     * referencing the array.
     *
     * Otherwise it will return an empty optional.
     */
    valijson::internal::optional<LibyamlArray> getArrayOptional() const
    {
        if (m_value.isSequence()) {
            return valijson::internal::make_optional(LibyamlArray(m_value));
        }

        return {};
    }

    /**
     * @brief   Retrieve the number of elements in the array
     *
     * If the referenced value is an array, this function will retrieve the
     * number of elements in the array and store it in the output variable
     * provided.
     *
     * @param   result  reference to size_t to set with result
     *
     * @returns true if the number of elements was retrieved, false otherwise.
     */
    bool getArraySize(size_t &result) const
    {
        if (m_value.isSequence()) {
            result = m_value.size();
            return true;
        }

        return false;
    }

    bool getBool(bool &result) const
    {
        if (m_value.isScalar() && libyaml::detail::parseBool(m_value.scalar(), result)) {
            return true;
        }

        return false;
    }

    bool getDouble(double &result) const
    {
        if (m_value.isScalar() && libyaml::detail::parseNumber(m_value.scalar(), result)) {
            return true;
        }

        return false;
    }

    bool getInteger(int64_t &result) const
    {
        if (m_value.isScalar() && libyaml::detail::parseInteger(m_value.scalar(), result)) {
            return true;
        }

        return false;
    }

    /**
     * @brief   Optionally return a LibyamlCppObject instance.
     *
     * If the referenced value is an object, this function will return a
     * valijson::internal::optional containing a LibyamlCppObject instance
     * referencing the object.
     *
     * Otherwise it will return an empty optional.
     */
    valijson::internal::optional<LibyamlCppObject> getObjectOptional() const
    {
        if (m_value.isMap()) {
            return valijson::internal::make_optional(LibyamlCppObject(m_value));
        }

        return {};
    }

    /**
     * @brief   Retrieve the number of members in the object
     *
     * If the referenced value is an object, this function will retrieve the
     * number of members in the object and store it in the output variable
     * provided.
     *
     * @param   result  reference to size_t to set with result
     *
     * @returns true if the number of members was retrieved, false otherwise.
     */
    bool getObjectSize(size_t &result) const
    {
        if (m_value.isMap()) {
            result = m_value.size();
            return true;
        }

        return false;
    }

    bool getString(std::string &result) const
    {
        if (m_value.isScalar()) {
            result = m_value.scalar();
            return true;
        }

        return false;
    }

    static bool hasStrictTypes()
    {
        return false;
    }

    bool isArray() const
    {
        return m_value.isSequence();
    }

    bool isBool() const
    {
        bool result = false;
        return m_value.isScalar() && libyaml::detail::parseBool(m_value.scalar(), result);
    }

    bool isDouble() const
    {
        double result = 0.0;
        return m_value.isScalar() && libyaml::detail::parseNumber(m_value.scalar(), result);
    }

    bool isInteger() const
    {
        int64_t result = 0;
        return m_value.isScalar() && libyaml::detail::parseInteger(m_value.scalar(), result);
    }

    bool isNull() const
    {
        return m_value.isNull();
    }

    bool isNumber() const
    {
        return false;
    }

    bool isObject() const
    {
        return m_value.isMap();
    }

    bool isString() const
    {
        return m_value.isScalar();
    }

  private:
    /// Reference to the contained libyaml DOM value.
    libyaml::Node m_value;
};

/**
 * @brief   An implementation of the Adapter interface supporting libyaml.
 *
 * This class is defined in terms of the BasicAdapter template class, which
 * helps to ensure that all of the Adapter implementations behave consistently.
 *
 * @see Adapter
 * @see BasicAdapter
 */
class LibyamlAdapter
    : public BasicAdapter<LibyamlAdapter, LibyamlArray, LibyamlCppObjectMember,
                          LibyamlCppObject, LibyamlValue>
{
  public:
    /// Construct a LibyamlAdapter that contains an undefined node
    LibyamlAdapter() : BasicAdapter() {}

    /// Construct a LibyamlAdapter containing a specific libyaml DOM value
    LibyamlAdapter(const libyaml::Node &value) : BasicAdapter(LibyamlValue{value})
    {
    }
};

/**
 * @brief   Class for iterating over values held in a YAML array.
 *
 * This class provides a YAML array iterator that dereferences as an instance
 * of LibyamlAdapter representing a value stored in the array.
 *
 * @see LibyamlArray
 */
class LibyamlArrayValueIterator
{
  public:
    using iterator_category = std::forward_iterator_tag;
    using value_type = LibyamlAdapter;
    using difference_type = LibyamlAdapter;
    using pointer = LibyamlAdapter *;
    using reference = LibyamlAdapter &;

    /**
     * @brief   Construct a new LibyamlArrayValueIterator.
     *
     * @param   itr  libyaml DOM sequence iterator to store
     */
    explicit LibyamlArrayValueIterator(const std::vector<libyaml::Node>::const_iterator &itr) : m_itr(itr) {}

    /// Returns a LibyamlAdapter that contains the value of the current
    /// element.
    LibyamlAdapter operator*() const
    {
        return LibyamlAdapter(*m_itr);
    }

    DerefProxy<LibyamlAdapter> operator->() const
    {
        return DerefProxy<LibyamlAdapter>(**this);
    }

    /**
     * @brief   Compare this iterator against another iterator.
     *
     * Note that this directly compares the iterators, not the underlying
     * values, and assumes that two identical iterators will point to the same
     * underlying object.
     *
     * @param   other  iterator to compare against
     *
     * @returns true   if the iterators are equal, false otherwise.
     */
    bool operator==(const LibyamlArrayValueIterator &other) const
    {
        return m_itr == other.m_itr;
    }

    bool operator!=(const LibyamlArrayValueIterator &other) const
    {
        return !(m_itr == other.m_itr);
    }

    const LibyamlArrayValueIterator &operator++()
    {
        m_itr++;

        return *this;
    }

    LibyamlArrayValueIterator operator++(int)
    {
        LibyamlArrayValueIterator iterator_pre(m_itr);
        ++(*this);
        return iterator_pre;
    }

    void advance(std::ptrdiff_t n)
    {
        for (std::ptrdiff_t i = 0; i < n; ++i)
            m_itr++;
    }

  private:
    std::vector<libyaml::Node>::const_iterator m_itr;
};

/**
 * @brief   Class for iterating over the members belonging to a YAML object.
 *
 * This class provides a YAML object iterator that dereferences as an instance
 * of LibyamlCppObjectMember representing one of the members of the object.
 *
 * @see LibyamlCppObject
 * @see LibyamlCppObjectMember
 */
class LibyamlCppObjectMemberIterator
{
  public:
    using iterator_category = std::forward_iterator_tag;
    using value_type = LibyamlCppObjectMember;
    using difference_type = LibyamlCppObjectMember;
    using pointer = LibyamlCppObjectMember *;
    using reference = LibyamlCppObjectMember &;

    /**
     * @brief   Construct an iterator over map entries.
     *
     * @param   itr  libyaml DOM map iterator to store
     */
    explicit LibyamlCppObjectMemberIterator(
        const std::vector<std::pair<std::string, libyaml::Node>>::const_iterator &itr)
        : m_itr(itr)
    {
    }

    /**
     * @brief   Returns a LibyamlCppObjectMember that contains the key and
     * value belonging to the object member identified by the iterator.
     */
    LibyamlCppObjectMember operator*() const
    {
        return LibyamlCppObjectMember(m_itr->first, LibyamlAdapter(m_itr->second));
    }

    DerefProxy<LibyamlCppObjectMember> operator->() const
    {
        return DerefProxy<LibyamlCppObjectMember>(**this);
    }

    /**
     * @brief   Compare this iterator with another iterator.
     *
     * Note that this directly compares the iterators, not the underlying
     * values, and assumes that two identical iterators will point to the same
     * underlying object.
     *
     * @param   other  Iterator to compare with
     *
     * @returns true if the underlying iterators are equal, false otherwise
     */
    bool operator==(const LibyamlCppObjectMemberIterator &other) const
    {
        return m_itr == other.m_itr;
    }

    bool operator!=(const LibyamlCppObjectMemberIterator &other) const
    {
        return !(m_itr == other.m_itr);
    }

    const LibyamlCppObjectMemberIterator &operator++()
    {
        m_itr++;

        return *this;
    }

    LibyamlCppObjectMemberIterator operator++(int)
    {
        LibyamlCppObjectMemberIterator iterator_pre(m_itr);
        ++(*this);
        return iterator_pre;
    }

  private:
    /// Internal copy of the original libyaml DOM iterator
    std::vector<std::pair<std::string, libyaml::Node>>::const_iterator m_itr;
};

/// Specialisation of the AdapterTraits template struct for LibyamlAdapter.
template <> struct AdapterTraits<valijson::adapters::LibyamlAdapter>
{
    typedef libyaml::Node DocumentType;

    static std::string adapterName()
    {
        return "LibyamlAdapter";
    }
};

inline bool LibyamlFrozenValue::equalTo(const Adapter &other, bool strict) const
{
    return LibyamlAdapter(m_value).equalTo(other, strict);
}

inline LibyamlArrayValueIterator LibyamlArray::begin() const
{
    if (!m_value.m_impl || !m_value.isSequence()) {
        static const std::vector<libyaml::Node> empty;
        return LibyamlArrayValueIterator(empty.begin());
    }
    return LibyamlArrayValueIterator(m_value.m_impl->seq.begin());
}

inline LibyamlArrayValueIterator LibyamlArray::end() const
{
    if (!m_value.m_impl || !m_value.isSequence()) {
        static const std::vector<libyaml::Node> empty;
        return LibyamlArrayValueIterator(empty.end());
    }
    return LibyamlArrayValueIterator(m_value.m_impl->seq.end());
}

inline LibyamlCppObjectMemberIterator LibyamlCppObject::begin() const
{
    if (!m_value.m_impl || !m_value.isMap()) {
        static const std::vector<std::pair<std::string, libyaml::Node>> empty;
        return LibyamlCppObjectMemberIterator(empty.begin());
    }
    return LibyamlCppObjectMemberIterator(m_value.m_impl->map.begin());
}

inline LibyamlCppObjectMemberIterator LibyamlCppObject::end() const
{
    if (!m_value.m_impl || !m_value.isMap()) {
        static const std::vector<std::pair<std::string, libyaml::Node>> empty;
        return LibyamlCppObjectMemberIterator(empty.end());
    }
    return LibyamlCppObjectMemberIterator(m_value.m_impl->map.end());
}

inline LibyamlCppObjectMemberIterator
LibyamlCppObject::find(const std::string &propertyName) const
{
    for (LibyamlCppObjectMemberIterator itr = begin(); itr != end(); ++itr) {
        if (itr->first == propertyName) {
            return itr;
        }
    }

    return end();
}

} // namespace adapters
} // namespace valijson
