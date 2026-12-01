#pragma once

#include <stddef.h>
#include <stdint.h>

// Dirty-rectangle bookkeeping for canvases that repaint only what moved.
namespace dirty_rects {

// Inclusive pixel bounds.
struct Rect {
    int x1, y1, x2, y2;

    bool empty() const { return x2 < x1 || y2 < y1; }
    int32_t area() const { return empty() ? 0 : int32_t(x2 - x1 + 1) * (y2 - y1 + 1); }
    bool intersects(const Rect& o) const {
        return !(empty() || o.empty() || x2 < o.x1 || o.x2 < x1 || y2 < o.y1 || o.y2 < y1);
    }
    bool contains(const Rect& o) const {
        return !empty() && !o.empty() && o.x1 >= x1 && o.x2 <= x2 && o.y1 >= y1 && o.y2 <= y2;
    }
};

inline Rect join(const Rect& a, const Rect& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    return {a.x1 < b.x1 ? a.x1 : b.x1, a.y1 < b.y1 ? a.y1 : b.y1,
            a.x2 > b.x2 ? a.x2 : b.x2, a.y2 > b.y2 ? a.y2 : b.y2};
}

inline Rect clip(const Rect& r, int w, int h) {
    return {r.x1 < 0 ? 0 : r.x1, r.y1 < 0 ? 0 : r.y1,
            r.x2 >= w ? w - 1 : r.x2, r.y2 >= h ? h - 1 : r.y2};
}

// Pairwise-disjoint rectangles; overlapping additions merge into their union.
template <size_t N>
class Set {
public:
    explicit Set(int w, int h) : w_(w), h_(h) {}

    void add(Rect r) {
        r = clip(r, w_, h_);
        if (r.empty() || overflow_) return;
        for (size_t i = 0; i < count_;) {
            if (rects_[i].intersects(r)) {
                r = join(r, rects_[i]);
                rects_[i] = rects_[--count_];
                i = 0;
            } else {
                ++i;
            }
        }
        if (count_ == N) { overflow_ = true; return; }
        rects_[count_++] = r;
    }

    bool intersects(const Rect& r) const {
        for (size_t i = 0; i < count_; ++i) if (rects_[i].intersects(r)) return true;
        return false;
    }

    bool contained(const Rect& r) const {
        Rect c = clip(r, w_, h_);
        if (c.empty()) return true;
        for (size_t i = 0; i < count_; ++i) if (rects_[i].contains(c)) return true;
        return false;
    }

    int32_t area() const {
        int32_t total = 0;
        for (size_t i = 0; i < count_; ++i) total += rects_[i].area();
        return total;
    }

    size_t size() const { return count_; }
    bool overflow() const { return overflow_; }
    const Rect& operator[](size_t i) const { return rects_[i]; }

private:
    Rect rects_[N];
    size_t count_ = 0;
    bool overflow_ = false;
    int w_, h_;
};

// Marks items that appeared, vanished or changed, then grows the set until every
// current item it touches lies wholly inside one rectangle, so redrawn items are
// painted once onto restored background and never blended over themselves.
template <size_t N, typename Item>
void collect(Set<N>& dirty, const Item* previous, size_t previous_count,
             const Item* current, size_t current_count) {
    auto find = [](const Item& item, const Item* list, size_t count) {
        for (size_t i = 0; i < count; ++i) if (list[i] == item) return true;
        return false;
    };
    for (size_t i = 0; i < previous_count; ++i)
        if (!find(previous[i], current, current_count)) dirty.add(previous[i].rect);
    for (size_t i = 0; i < current_count; ++i)
        if (!find(current[i], previous, previous_count)) dirty.add(current[i].rect);
    for (bool grew = true; grew && !dirty.overflow();) {
        grew = false;
        for (size_t i = 0; i < current_count; ++i) {
            if (dirty.intersects(current[i].rect) && !dirty.contained(current[i].rect)) {
                dirty.add(current[i].rect);
                grew = true;
            }
        }
    }
}

} // namespace dirty_rects
