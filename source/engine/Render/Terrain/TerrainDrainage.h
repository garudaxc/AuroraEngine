#pragma once

#include "Render/Terrain/TerrainGenerator.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace Aurora::TerrainDetail
{
// A temporary drainage tree. Outlets are the boundary samples. The flood only
// raises its own routing keys, leaving the actual lake beds available for carving.
struct Drainage
{
    const int n;
    const float dx, dy, diagonal;
    const Vector2f origin;
    const std::array<int, 8> offsets;
    const std::array<float, 8> lengths;
    std::atomic<bool>* cancel;
    std::vector<int> receiver, order, area;

    Drainage(const TerrainCpuField& field, std::atomic<bool>* flag)
        : n(static_cast<int>(field.resolution)), dx(field.CellSizeX()), dy(field.CellSizeY()),
          diagonal(std::hypot(dx, dy)), origin(field.WorldMinXY()),
          offsets{1, -1, n, -n, n + 1, n - 1, -n + 1, -n - 1},
          lengths{dx, dx, dy, dy, diagonal, diagonal, diagonal, diagonal}, cancel(flag) {}

    bool Cancelled() const { return cancel && cancel->load(std::memory_order_relaxed); }

    Vector2f Position(int i) const
    {
        return origin + Vector2f(static_cast<float>(i % n) * dx, static_cast<float>(i / n) * dy);
    }

    float Length(int i, int j) const
    {
        const int step = std::abs(i - j);
        return step == n ? dy : (step == 1 ? dx : diagonal);
    }

    bool Route(const std::vector<float>& h, std::vector<uint16_t>* floodLevels = nullptr,
        const std::vector<uint8_t>* outlets = nullptr, const float* mobility = nullptr)
    {
        // 16-bit priority buckets give O(grid size + 65536) work even when a
        // large plateau drains through one spillway. Reuse area as FIFO links.
        struct Bucket { int first = -1, last = -1; };
        std::vector<Bucket> queues(65536);
        std::vector<uint16_t> key(h.size());
        const auto range = std::minmax_element(h.begin(), h.end());
        const float scale = 65535.0f / (std::max)(0.001f, *range.second - *range.first);
        receiver.assign(h.size(), -1);
        area.assign(h.size(), -1);
        order.clear();
        order.reserve(h.size());

        auto queue = [&](int i, int parent, int level) {
            receiver[i] = parent;
            const float value = (h[i] - *range.first) * scale;
            key[i] = static_cast<uint16_t>((std::max)(level, static_cast<int>(std::clamp(value, 0.f, 65535.f) + 0.5f)));
            Bucket& q = queues[key[i]];
            if (q.first == -1)
                q.first = i;
            else
                area[q.last] = i;
            q.last = i;
        };
        for (int i = 0; i < n; ++i)
        {
            queue(i, i, 0);
            queue(n * n - 1 - i, n * n - 1 - i, 0);
            if (i > 0 && i + 1 < n)
            {
                queue(i * n, i * n, 0);
                queue(i * n + n - 1, i * n + n - 1, 0);
            }
        }
        // At landscape scales an authored river can drain the catchments on both banks.
        // Seed each guide cell once. Existing edge outlets retain their FIFO order.
        if (outlets)
            for (int i = 0; i < n * n; ++i)
                if ((*outlets)[i] && receiver[i] < 0) queue(i, i, 0);
        for (int level = 0; level <= 65535; ++level)
        {
            Bucket& q = queues[level];
            while (q.first != -1)
            {
                if ((order.size() & 16383u) == 0u && Cancelled())
                    return false;
                const int i = q.first;
                q.first = area[i];
                // For multi-flow transport retain each cell's flood rank in
                // place of the D8 catchment size. FIFO ties then form a DAG.
                area[i] = floodLevels ? static_cast<int>(order.size()) : 1;
                order.push_back(i);
                // Every strictly lower neighbour has already drained. On flats
                // the FIFO predecessor supplies a strictly earlier receiver.
                const int x = i % n;
                const bool edge = receiver[i] == i;
                float best = 0.0f;
                for (int k = 0; k < 8; ++k)
                {
                    const int j = i + offsets[k];
                    if (edge && (j < 0 || j >= n * n || std::abs(j % n - x) > 1))
                        continue;
                    if (receiver[j] == -1)
                        queue(j, i, level);
                    else if (!floodLevels && !edge && key[j] < level)
                    {
                        // Vary resistance between downhill neighbours on the
                        // landscape grid. A lower flood key remains mandatory.
                        const float slope = static_cast<float>(level - key[j]) / lengths[k] *
                            (mobility ? mobility[j] : 1.f);
                        if (slope > best)
                        {
                            best = slope;
                            receiver[i] = j;
                        }
                    }
                }
            }
        }
        if (floodLevels)
        {
            floodLevels->swap(key);
            return !Cancelled();
        }
        for (auto it = order.rbegin(); it != order.rend(); ++it)
        {
            const int i = *it;
            if (receiver[i] != i)
                area[receiver[i]] += area[i];
        }
        return !Cancelled();
    }
};

} // namespace Aurora::TerrainDetail
