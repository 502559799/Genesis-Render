#include "scene/world_2d_json.hpp"
#include <stdexcept>

namespace Genesis::ECS
{
    namespace
    {
        using Json = nlohmann::json;
        Json pack(Math::Vec2 v) { return {v.x, v.y}; }
        Json pack(Math::Color c) { return {c.r, c.g, c.b, c.a}; }

        float number(const Json &v, const char *key, float lo, float hi)
        {
            if (v.is_number())
            {
                const auto value = v.get<float>();
                if (value >= lo && value <= hi) return float(value);
            }
            throw std::invalid_argument(std::string("invalid 2D parameter: ") + key);
        }
        int integer(const Json &j, const char *key, int fallback, int lo, int hi)
        {
            if (!j.contains(key)) return fallback;
            if (!j.at(key).is_number_integer()) throw std::invalid_argument(key);
            return int(number(j.at(key), key, float(lo), float(hi)));
        }
        Math::Vec2 pair(const Json &j, const char *key, Math::Vec2 fallback, float lo = -1e7f)
        {
            if (!j.contains(key)) return fallback;
            const auto &v = j.at(key);
            if (!v.is_array() || v.size() != 2) throw std::invalid_argument(key);
            return {number(v[0], key, lo, 1e7f), number(v[1], key, lo, 1e7f)};
        }
        Math::Color color(const Json &j, const char *key, Math::Color fallback)
        {
            if (!j.contains(key)) return fallback;
            const auto &v = j.at(key);
            if (!v.is_array() || v.size() != 4) throw std::invalid_argument(key);
            return {number(v[0], key, 0, 1), number(v[1], key, 0, 1),
                    number(v[2], key, 0, 1), number(v[3], key, 0, 1)};
        }

        template<class T> void visual(const Json &j, T &out)
        {
            out.position = pair(j, "position", out.position);
            out.z_index = integer(j, "z_index", out.z_index, -100000, 100000);
            out.visible = j.value("visible", true);
            out.texture = j.value("texture", std::string{});
            out.tint = color(j, "tint", out.tint);
        }
    }

    void from_json(const Json &j, TileMapComponent &m)
    {
        m = {};
        visual(j, m);
        // genesis_generate_tilemap v1 also emits flat one-based cells. Only the
        // terrain is imported. Object markers remain in the source document.
        const bool generated = j.contains("tiles");
        if (generated && (j.value("schema_version", 0) != 1 || !j.contains("tileset") ||
                          !j.contains("width") || !j.contains("height")))
            throw std::invalid_argument("expected a generated v1 tilemap");
        m.columns = integer(j, generated ? "width" : "columns", m.columns, 1, m.max_side);
        m.rows = integer(j, generated ? "height" : "rows", m.rows, 1, m.max_side);
        if (m.columns * m.rows > m.max_cells) throw std::invalid_argument("tilemap exceeds cell limit");
        m.tile_size = integer(j, "tile_size", m.tile_size, 1, 4096);
        const auto &atlas = generated ? j.at("tileset") : j;
        if (generated) m.texture = atlas.at("texture").get<std::string>();
        m.atlas_columns = integer(atlas, generated ? "cols" : "atlas_columns", 1, 1, 256);
        m.atlas_rows = integer(atlas, generated ? "rows" : "atlas_rows", 1, 1, 256);
        m.solid = j.value("solid", true);
        m.one_way_id = integer(j, "one_way_id", 0, 0, std::min(65535, m.atlas_columns * m.atlas_rows));
        m.cells.assign(m.columns * m.rows, 0);
        if (!generated && !j.contains("cells")) return;
        const auto &cells = j.at(generated ? "tiles" : "cells");
        if (!cells.is_array() || cells.size() != m.cells.size()) throw std::invalid_argument("tilemap cells length mismatch");
        for (size_t i = 0; i < cells.size(); ++i)
        {
            if (!cells[i].is_number_integer()) throw std::invalid_argument("tilemap cell must be an integer");
            m.cells[i] = uint16_t(number(cells[i], "tile id", 0, float(std::min(65535, m.atlas_columns * m.atlas_rows))));
        }
    }

    void to_json(Json &j, const TileMapComponent &m)
    {
        j = {{"position", pack(m.position)}, {"columns", m.columns}, {"rows", m.rows}, {"tile_size", m.tile_size},
             {"atlas_columns", m.atlas_columns}, {"atlas_rows", m.atlas_rows}, {"solid", m.solid}, {"cells", m.cells},
             {"one_way_id", m.one_way_id}, {"visible", m.visible}, {"tint", pack(m.tint)}, {"texture", m.texture}, {"z_index", m.z_index}};
    }

    void from_json(const Json &j, Camera2DComponent &c)
    {
        c = {};
        c.center = pair(j, "center", c.center);
        c.offset = pair(j, "offset", c.offset);
        c.zoom = number(j.value("zoom", Json(c.zoom)), "zoom", 0.05f, 100.f);
        c.view_height = number(j.value("view_height", Json(c.view_height)), "view_height", 1, 32768);
        c.follow = j.value("follow", std::string{});
        c.active = j.value("active", true);
        c.bounded = j.value("bounded", false);
        c.bounds_min = pair(j, "bounds_min", c.bounds_min);
        c.bounds_max = pair(j, "bounds_max", c.bounds_max);
        if (c.bounded && (c.bounds_min.x >= c.bounds_max.x || c.bounds_min.y >= c.bounds_max.y))
            throw std::invalid_argument("invalid camera2d bounds");
        c.background = color(j, "background", c.background);
    }

    void to_json(Json &j, const Camera2DComponent &c)
    {
        j = {{"center", pack(c.center)}, {"offset", pack(c.offset)}, {"zoom", c.zoom}, {"view_height", c.view_height},
             {"active", c.active}, {"follow", c.follow}, {"bounded", c.bounded}, {"bounds_min", pack(c.bounds_min)},
             {"bounds_max", pack(c.bounds_max)}, {"background", pack(c.background)}};
    }

    void from_json(const Json &j, Body2DComponent &b)
    {
        b = {};
        visual(j, b);
        b.size = pair(j, "size", b.size, 0.01f);
        b.velocity = pair(j, "velocity", b.velocity);
        b.dynamic = j.value("dynamic", true);
        b.sensor = j.value("sensor", false);
        b.gravity = number(j.value("gravity", Json(b.gravity)), "gravity", -1e6f, 1e6f);
        b.restitution = number(j.value("restitution", Json(b.restitution)), "restitution", 0, 1);
    }

    void to_json(Json &j, const Body2DComponent &b)
    {
        j = {{"position", pack(b.position)}, {"size", pack(b.size)}, {"velocity", pack(b.velocity)},
             {"dynamic", b.dynamic}, {"sensor", b.sensor}, {"gravity", b.gravity}, {"restitution", b.restitution},
             {"visible", b.visible}, {"tint", pack(b.tint)}, {"texture", b.texture}, {"z_index", b.z_index}};
    }
}
