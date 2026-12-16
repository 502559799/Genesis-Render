#include "editor/core/frame_history.hpp"

namespace Genesis::Editor
{
    Profile::Metric FrameSample::largest(Profile::Metric first, Profile::Metric last) const
    {
        auto best = first;
        for (int i = first + 1; i <= last; ++i)
            if (counters[i].ms > counters[best].ms) best = Profile::Metric(i);
        return best;
    }

    const char *FrameSample::waitSite() const
    {
        auto wait = largest(Profile::Fence, Profile::Readback);
        return counters[wait].calls ? Profile::labels[wait] : "none observed";
    }

    nlohmann::json FrameSample::json() const
    {
        using Json = nlohmann::json;
        const auto *times = result();
        auto value = [](double ms) -> Json { return ms < 0 ? Json(nullptr) : Json(ms); };
        Json row = {
            {"frame", index}, {"workspace", workspace}, {"tracy_connected", tracy_connected}, {"wall_ms", wall_ms}, {"simulation_step_ms", simulation_ms},
            {"slow", slow()}, {"threshold_ms", threshold}, {"gpu_ms", value(times ? times->ms : -1)},
            {"gpu_state", !gpu ? "unavailable" : !times ? "pending" : times->ms < 0 ? "invalid" : "ready"},
            {"gpu_source", gpu_note}, {"largest_stage", Profile::labels[largest(Profile::Input, Profile::Editor)]},
            {"longest_wait_site", waitSite()}, {"last_import", import_path},
            {"requested", render.requested_pipeline}, {"effective", render.effective_pipeline},
            {"skipped_main", render.editor_skipped_main}, {"fallback", render.pipeline_fallback},
            {"source_error", source_error}, {"draw_calls", render.draw_calls}, {"uniform_bytes", render.uniform_bytes},
            {"dropped_passes", dropped}, {"passes", Json::array()}, {"routes", Json::array()}
        };
        for (int i = 0; i < Profile::Count; ++i)
        {
            const auto &c = counters[i];
            row[i < Profile::Fence ? "stages" : "details"][Profile::labels[i]] =
                {{"ms", c.ms}, {"calls", c.calls}};
        }
        row["upload_bytes"] = counters[Profile::Upload].units;
        row["preview_pixels"] = counters[Profile::Preview].units;
        for (size_t i = 0; i < passes.size(); ++i)
        {
            const auto &p = passes[i];
            row["passes"].push_back({{"pass_id", i}, {"name", p.name}, {"node", p.node}, {"preview", p.preview},
                {"cpu_ms", p.ms}, {"gpu_ms", value(times ? times->passes[i] : -1)},
                {"longest_wait_site", p.longest_wait == Profile::Count ? "" : Profile::labels[p.longest_wait]},
                {"longest_wait_ms", p.wait_ms}});
        }
        for (const auto &r : routes)
            row["routes"].push_back({{"node", r.node}, {"feature", r.feature.id},
                {"status", RHI::supportName(r.feature.support)}, {"path", r.feature.path},
                {"cause", RHI::causeName(r.feature.cause)}, {"reason", r.reason()}});
        return row;
    }

    void FrameHistory::append(Sample sample)
    {
        sample->threshold = threshold;
        recent.push_back(sample);
        if (recent.size() > capacity) recent.pop_front();
        if (!sample->slow()) return;
        if (sample->workspace == "3D") last_3d_slow = sample;
        slow.push_back(sample);
        if (slow.size() > slow_capacity) slow.pop_front();
        if (!worst || sample->wall_ms > worst->wall_ms) worst = sample;
    }

    void FrameHistory::clear()
    {
        recent.clear();
        slow.clear();
        pinned.reset();
        worst.reset();
        last_3d_slow.reset();
    }

    FrameHistory::Sample FrameHistory::selected() const
    {
        return pinned ? pinned : recent.empty() ? nullptr : recent.back();
    }

    nlohmann::json FrameHistory::report() const
    {
        nlohmann::json doc = {{"schema_version", 1}, {"threshold_ms", threshold},
            {"frames", nlohmann::json::array()}, {"slow_frames", nlohmann::json::array()}};
        for (auto &s : recent) doc["frames"].push_back(s->json());
        for (auto &s : slow) doc["slow_frames"].push_back(s->json());
        if (worst) doc["worst"] = worst->json();
        if (last_3d_slow) doc["last_3d_slow"] = last_3d_slow->json();
        return doc;
    }
}
