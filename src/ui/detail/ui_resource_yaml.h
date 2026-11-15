#pragma once

#include "core/io/filesystem_path.h"
#include "core/memory/cpu_allocator.h"
#include "resource/resource_contract.h"

#include <charconv>
#include <cmath>
#include <exception>
#include <fkYAML/node.hpp>
#include <system_error>

namespace arp::ui::detail::resource_yaml {
using YamlNode = fkyaml::node;

inline arp::core::pmr::String resourceText(const char* value)
{
    return arp::core::pmr::String(value, &arp::core::defaultCpuMemoryResource());
}

inline arp::core::pmr::String pathToText(const std::filesystem::path& path)
{
    return arp::core::FilePath::utf8(path);
}

inline const YamlNode* findMappingValue(const YamlNode& mapping, const char* key)
{
    if (!mapping.is_mapping()) {
        return nullptr;
    }
    const auto& values = mapping.get_value_ref<const YamlNode::mapping_type&>();
    const auto found = values.find(YamlNode(key));
    return found == values.end() ? nullptr : &found->second;
}

inline arp::core::pmr::String yamlString(const YamlNode& node)
{
    const auto& value = node.get_value_ref<const YamlNode::string_type&>();
    return arp::core::pmr::String(
        value.data(), value.size(), &arp::core::defaultCpuMemoryResource());
}

inline bool yamlNumber(const YamlNode& node, float& out)
{
    if (node.is_float_number()) {
        out = static_cast<float>(node.get_value<double>());
        return std::isfinite(out);
    }
    if (node.is_integer()) {
        out = static_cast<float>(node.get_value<YamlNode::integer_type>());
        return std::isfinite(out);
    }
    return false;
}

inline bool yamlUnsigned(const YamlNode& node, std::uint32_t& out)
{
    if (!node.is_integer()) {
        return false;
    }
    const auto value = node.get_value<YamlNode::integer_type>();
    if (value <= 0) {
        return false;
    }
    out = static_cast<std::uint32_t>(value);
    return true;
}

inline bool yamlStringSequence(
    const YamlNode& node, arp::core::pmr::Vector<arp::core::pmr::String>& out)
{
    if (!node.is_sequence()) {
        return false;
    }
    for (const auto& item : node.get_value_ref<const YamlNode::sequence_type&>()) {
        if (!item.is_string()) {
            return false;
        }
        out.push_back(yamlString(item));
    }
    return true;
}

inline bool validResourceStatus(const arp::core::pmr::String& status)
{
    return arp::resource::validateResourceStatus({status.data(), status.size()},
        {
            arp::resource::ResourceStatus::ContractComplete,
            arp::resource::ResourceStatus::PrototypeComplete,
        },
        "UI theme or atlas metadata resource")
        .success;
}

inline bool parseYamlText(const arp::core::pmr::String& source,
    const char* label,
    YamlNode& out,
    arp::core::pmr::String& diagnostics)
{
    try {
        out = YamlNode::deserialize(source.data(), source.data() + source.size());
    } catch (const std::exception& err) {
        diagnostics = resourceText(label);
        diagnostics += " parse failed: ";
        diagnostics += err.what();
        return false;
    }
    if (!out.is_mapping()) {
        diagnostics = resourceText(label);
        diagnostics += " root must be a mapping.";
        return false;
    }
    return true;
}

inline bool requireRootContract(const YamlNode& root,
    const char* typeValue,
    const char* contractValue,
    const char* label,
    arp::core::pmr::String& diagnostics)
{
    const auto* type = findMappingValue(root, "type");
    const auto* contractVersion = findMappingValue(root, "contractVersion");
    if (type == nullptr || !type->is_string() || contractVersion == nullptr
        || !contractVersion->is_string() || yamlString(*type) != resourceText(typeValue)
        || yamlString(*contractVersion) != resourceText(contractValue)) {
        diagnostics = resourceText(label);
        diagnostics += " requires type ";
        diagnostics += typeValue;
        diagnostics += " and contractVersion ";
        diagnostics += contractValue;
        return false;
    }
    return true;
}

inline void appendUnsigned(arp::core::pmr::String& out, std::uint64_t value)
{
    char buffer[32]{};
    const auto converted = std::to_chars(buffer, buffer + sizeof(buffer), value);
    if (converted.ec == std::errc{}) {
        out.append(buffer, static_cast<std::size_t>(converted.ptr - buffer));
    }
}

inline void appendIndentedBlock(
    arp::core::pmr::String& out, const arp::core::pmr::String& textBlock, const char* indent)
{
    out += indent;
    for (const char ch : textBlock) {
        out.push_back(ch);
        if (ch == '\n') {
            out += indent;
        }
    }
    if (out.empty() || out.back() != '\n') {
        out += "\n";
    }
}

} // namespace arp::ui::detail::resource_yaml
