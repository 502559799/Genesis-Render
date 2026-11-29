/*
 * Genesis Render - see webgpu_wgsl_reflect.h.  Small fault-tolerant scanner for
 * `@group(g) @binding(b) ... var<space[, access]> name : Type;` declarations.
 */
#include "rhi/webgpu/webgpu_wgsl_reflect.h"

#include <cctype>
#include <cstddef>

namespace Genesis
{
    namespace RHI
    {
        namespace
        {
            void skipSpaces(const std::string &s, size_t &i)
            {
                while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r'))
                    ++i;
            }

            // Starting at the '@' of an attribute, parses `@name( <number> )`.
            // On success advances i past the closing ')' and stores value.
            bool parseUintAttr(const std::string &s, size_t &i, const char *name, uint32_t &value)
            {
                const size_t name_len = [&] {
                    size_t n = 0;
                    while (name[n]) ++n;
                    return n;
                }();
                if (s.compare(i + 1, name_len, name) != 0) return false;
                size_t p = i + 1 + name_len;
                skipSpaces(s, p);
                if (p >= s.size() || s[p] != '(') return false;
                ++p;
                skipSpaces(s, p);
                uint64_t v = 0;
                bool any = false;
                while (p < s.size() && std::isdigit(static_cast<unsigned char>(s[p])))
                {
                    v = v * 10 + uint64_t(s[p] - '0');
                    any = true;
                    ++p;
                }
                if (!any) return false;
                skipSpaces(s, p);
                if (p >= s.size() || s[p] != ')') return false;
                i = p + 1;
                value = static_cast<uint32_t>(v);
                return true;
            }

            bool isIdentStart(char c) { return std::isalpha(static_cast<unsigned char>(c)) || c == '_'; }
            bool isIdentChar(char c)
            {
                return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
            }

            WgslResourceKind classify(const std::string &space, const std::string &decl, bool &read_only)
            {
                read_only = false;
                // decl is the text between `var` and the terminating ';'.
                if (space == "uniform") return WgslResourceKind::UniformBuffer;
                if (space == "storage")
                {
                    // `<storage, read>` vs `<storage, read_write>` (naga spelling).
                    if (decl.find("read_write") == std::string::npos &&
                        decl.find(", read") != std::string::npos)
                        read_only = true;
                    else if (decl.find("read") != std::string::npos &&
                             decl.find("write") == std::string::npos)
                        read_only = true;
                    return WgslResourceKind::StorageBuffer;
                }
                // Plain `var name : type;` resource handles.
                if (decl.find("texture_storage") != std::string::npos)
                {
                    if (decl.find("write") == std::string::npos && decl.find("read") != std::string::npos)
                        read_only = true;
                    return WgslResourceKind::StorageTexture;
                }
                // Match the sampler type token exactly (sampler / sampler_comparison),
                // not e.g. a struct field name containing the substring.
                size_t colon = decl.find(':');
                std::string type = colon != std::string::npos ? decl.substr(colon + 1) : decl;
                auto startsWithType = [&](const char *tok) -> bool {
                    size_t p = type.find_first_not_of(" \t\r\n");
                    if (p == std::string::npos) return false;
                    size_t n = 0;
                    while (tok[n]) ++n;
                    if (type.compare(p, n, tok) != 0) return false;
                    char after = p + n < type.size() ? type[p + n] : ' ';
                    return !(isIdentChar(after)); // token boundary (allow '<', space, ';')
                };
                if (startsWithType("sampler")) return WgslResourceKind::Sampler;
                if (type.find("texture_") != std::string::npos) return WgslResourceKind::Texture;
                return WgslResourceKind::Unknown;
            }
        } // namespace

        const char *wgslKindName(WgslResourceKind k)
        {
            switch (k)
            {
            case WgslResourceKind::UniformBuffer: return "uniform";
            case WgslResourceKind::StorageBuffer: return "storage";
            case WgslResourceKind::Texture: return "texture";
            case WgslResourceKind::Sampler: return "sampler";
            case WgslResourceKind::StorageTexture: return "storage_texture";
            default: return "unknown";
            }
        }

        std::vector<WgslBindingInfo> parseWgslBindings(const std::string &src)
        {
            std::vector<WgslBindingInfo> out;
            size_t pos = 0;
            const uint32_t NO_VALUE = 0xFFFFFFFFu;

            while (true)
            {
                size_t g_at = src.find("@group", pos);
                if (g_at == std::string::npos) break;

                size_t i = g_at;
                uint32_t group = NO_VALUE;
                if (!parseUintAttr(src, i, "group", group))
                {
                    pos = g_at + 6;
                    continue;
                }

                // Between @group and the terminating ';' we expect @binding then var.
                size_t semi = src.find(';', i);
                size_t b_at = src.find("@binding", i);
                if (semi == std::string::npos || b_at == std::string::npos || b_at > semi)
                {
                    pos = i;
                    continue;
                }
                size_t j = b_at;
                uint32_t binding = NO_VALUE;
                if (!parseUintAttr(src, j, "binding", binding))
                {
                    pos = b_at + 8;
                    continue;
                }

                // Find the `var` keyword between the binding attribute and ';'.
                size_t var_at = std::string::npos;
                for (size_t k = j; k + 3 <= semi; ++k)
                {
                    if (src[k] == 'v' && src.compare(k, 3, "var") == 0)
                    {
                        char before = k > 0 ? src[k - 1] : ' ';
                        char afterc = k + 3 < src.size() ? src[k + 3] : ' ';
                        if (!isIdentChar(before) && !isIdentChar(afterc))
                        {
                            var_at = k;
                            break;
                        }
                    }
                }
                if (var_at == std::string::npos)
                {
                    pos = semi + 1;
                    continue;
                }

                WgslBindingInfo info;
                info.group = group;
                info.binding = binding;

                size_t p = var_at + 3;
                skipSpaces(src, p);

                // Optional address-space / access group `<uniform>` or `<storage, read>`.
                std::string space;
                std::string space_full;
                if (p < semi && src[p] == '<')
                {
                    size_t close = src.find('>', p);
                    if (close != std::string::npos && close < semi)
                    {
                        space_full = src.substr(p + 1, close - p - 1);
                        size_t comma = space_full.find(',');
                        space = (comma == std::string::npos ? space_full : space_full.substr(0, comma));
                        // trim
                        while (!space.empty() && std::isspace((unsigned char)space.front())) space.erase(space.begin());
                        while (!space.empty() && std::isspace((unsigned char)space.back())) space.pop_back();
                        for (char &c : space) c = (char)std::tolower((unsigned char)c);
                        p = close + 1;
                    }
                }

                skipSpaces(src, p);
                // Variable name.
                size_t name_start = p;
                if (p < semi && isIdentStart(src[p]))
                {
                    while (p < semi && isIdentChar(src[p])) ++p;
                    info.name = src.substr(name_start, p - name_start);
                }

                std::string decl = src.substr(var_at, semi - var_at);
                info.address_space = space;
                // Type expression after the colon.
                size_t colon = src.find(':', name_start);
                if (colon != std::string::npos && colon < semi)
                {
                    size_t end = semi;
                    while (end > colon + 1 &&
                           std::isspace((unsigned char)src[end - 1]))
                        --end;
                    info.type_expr = src.substr(colon + 1, end - colon - 1);
                    size_t a = info.type_expr.find_first_not_of(" \t\r\n");
                    if (a != std::string::npos) info.type_expr = info.type_expr.substr(a);
                }

                info.kind = classify(space, decl, info.read_only);
                out.push_back(info);

                pos = semi + 1;
            }
            return out;
        }

    } // namespace RHI
} // namespace Genesis
