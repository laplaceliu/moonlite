#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace moonlite {

struct Vec2 {
    float x{0.0f}, y{0.0f};
    constexpr Vec2 operator+(const Vec2& o) const noexcept { return {x + o.x, y + o.y}; }
    constexpr Vec2 operator-(const Vec2& o) const noexcept { return {x - o.x, y - o.y}; }
    constexpr Vec2 operator*(float s) const noexcept { return {x * s, y * s}; }
};

struct Vec3 {
    float x{0.0f}, y{0.0f}, z{0.0f};

    constexpr Vec3 operator+(const Vec3& o) const noexcept { return {x + o.x, y + o.y, z + o.z}; }
    constexpr Vec3 operator-(const Vec3& o) const noexcept { return {x - o.x, y - o.y, z - o.z}; }
    constexpr Vec3 operator-() const noexcept { return {-x, -y, -z}; }
    constexpr Vec3 operator*(float s) const noexcept { return {x * s, y * s, z * s}; }
    constexpr Vec3 operator*(const Vec3& o) const noexcept { return {x * o.x, y * o.y, z * o.z}; }
    constexpr Vec3& operator+=(const Vec3& o) noexcept {
        x += o.x;
        y += o.y;
        z += o.z;
        return *this;
    }
    constexpr Vec3& operator-=(const Vec3& o) noexcept {
        x -= o.x;
        y -= o.y;
        z -= o.z;
        return *this;
    }

    static constexpr float dot(const Vec3& a, const Vec3& b) noexcept {
        return a.x * b.x + a.y * b.y + a.z * b.z;
    }

    static constexpr Vec3 cross(const Vec3& a, const Vec3& b) noexcept {
        return {
            a.y * b.z - a.z * b.y,
            a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x,
        };
    }

    float length_sq() const noexcept { return dot(*this, *this); }
    float length() const noexcept { return std::sqrt(length_sq()); }

    Vec3 normalized() const noexcept {
        const float len = length();
        if (len <= 1e-8f) return {0.0f, 0.0f, 0.0f};
        const float inv = 1.0f / len;
        return {x * inv, y * inv, z * inv};
    }

    static constexpr Vec3 lerp(const Vec3& a, const Vec3& b, float t) noexcept {
        return a + (b - a) * t;
    }
};

struct Vec4 {
    float x{0.0f}, y{0.0f}, z{0.0f}, w{0.0f};
};

struct Quat {
    float x{0.0f}, y{0.0f}, z{0.0f}, w{1.0f};

    static constexpr Quat identity() noexcept { return {0.0f, 0.0f, 0.0f, 1.0f}; }

    Quat normalized() const noexcept {
        const float len_sq = x * x + y * y + z * z + w * w;
        if (len_sq <= 1e-12f) return identity();
        const float inv = 1.0f / std::sqrt(len_sq);
        return {x * inv, y * inv, z * inv, w * inv};
    }

    constexpr Quat operator*(const Quat& r) const noexcept {
        return {
            w * r.x + x * r.w + y * r.z - z * r.y,
            w * r.y - x * r.z + y * r.w + z * r.x,
            w * r.z + x * r.y - y * r.x + z * r.w,
            w * r.w - x * r.x - y * r.y - z * r.z,
        };
    }

    Vec3 rotate(const Vec3& v) const noexcept {
        const Vec3 qv{x, y, z};
        const Vec3 t = Vec3::cross(qv, v) * 2.0f;
        return v + t * w + Vec3::cross(qv, t);
    }

    static Quat from_axis_angle(const Vec3& axis, float radians) noexcept {
        const Vec3 n = axis.normalized();
        const float half = radians * 0.5f;
        const float s = std::sin(half);
        return {n.x * s, n.y * s, n.z * s, std::cos(half)};
    }

    static Quat slerp(const Quat& a, const Quat& b, float t) noexcept {
        float cos_theta = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
        Quat b2 = b;
        if (cos_theta < 0.0f) {
            cos_theta = -cos_theta;
            b2 = {-b.x, -b.y, -b.z, -b.w};
        }
        if (cos_theta > 0.9995f) {
            return Quat{
                a.x + (b2.x - a.x) * t,
                a.y + (b2.y - a.y) * t,
                a.z + (b2.z - a.z) * t,
                a.w + (b2.w - a.w) * t,
            }.normalized();
        }
        const float theta = std::acos(std::clamp(cos_theta, -1.0f, 1.0f));
        const float sin_theta = std::sin(theta);
        const float w1 = std::sin((1.0f - t) * theta) / sin_theta;
        const float w2 = std::sin(t * theta) / sin_theta;
        return {
            a.x * w1 + b2.x * w2,
            a.y * w1 + b2.y * w2,
            a.z * w1 + b2.z * w2,
            a.w * w1 + b2.w * w2,
        };
    }
};

struct alignas(16) Mat4 {
    // Column-major 4x4 matrix matching WGSL mat4x4<f32>
    float m[16]{
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, 1, 0,
        0, 0, 0, 1,
    };

    static constexpr Mat4 identity() noexcept { return Mat4{}; }

    static Mat4 from_trs(const Vec3& t, const Quat& r, const Vec3& s) noexcept {
        const Quat q = r.normalized();
        const float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
        const float xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
        const float wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;

        Mat4 out;
        out.m[0] = (1.0f - 2.0f * (yy + zz)) * s.x;
        out.m[1] = (2.0f * (xy + wz)) * s.x;
        out.m[2] = (2.0f * (xz - wy)) * s.x;
        out.m[3] = 0.0f;

        out.m[4] = (2.0f * (xy - wz)) * s.y;
        out.m[5] = (1.0f - 2.0f * (xx + zz)) * s.y;
        out.m[6] = (2.0f * (yz + wx)) * s.y;
        out.m[7] = 0.0f;

        out.m[8] = (2.0f * (xz + wy)) * s.z;
        out.m[9] = (2.0f * (yz - wx)) * s.z;
        out.m[10] = (1.0f - 2.0f * (xx + yy)) * s.z;
        out.m[11] = 0.0f;

        out.m[12] = t.x;
        out.m[13] = t.y;
        out.m[14] = t.z;
        out.m[15] = 1.0f;
        return out;
    }

    static Mat4 perspective_zo(float fov_y_radians, float aspect, float z_near, float z_far) noexcept {
        const float f = 1.0f / std::tan(fov_y_radians * 0.5f);
        Mat4 out{};
        for (float& v : out.m) v = 0.0f;
        out.m[0] = f / aspect;
        out.m[5] = f;
        out.m[10] = z_far / (z_near - z_far);
        out.m[11] = -1.0f;
        out.m[14] = (z_far * z_near) / (z_near - z_far);
        return out;
    }

    static Mat4 ortho_zo(float left, float right, float bottom, float top, float z_near, float z_far) noexcept {
        Mat4 out{};
        for (float& v : out.m) v = 0.0f;
        out.m[0] = 2.0f / (right - left);
        out.m[5] = 2.0f / (top - bottom);
        out.m[10] = 1.0f / (z_near - z_far);
        out.m[12] = -(right + left) / (right - left);
        out.m[13] = -(top + bottom) / (top - bottom);
        out.m[14] = z_near / (z_near - z_far);
        out.m[15] = 1.0f;
        return out;
    }

    static Mat4 look_at(const Vec3& eye, const Vec3& target, const Vec3& up) noexcept {
        const Vec3 f = (target - eye).normalized();
        const Vec3 r = Vec3::cross(f, up).normalized();
        const Vec3 u = Vec3::cross(r, f);
        Mat4 out{};
        out.m[0] = r.x;  out.m[4] = r.y;  out.m[8] = r.z;   out.m[12] = -Vec3::dot(r, eye);
        out.m[1] = u.x;  out.m[5] = u.y;  out.m[9] = u.z;   out.m[13] = -Vec3::dot(u, eye);
        out.m[2] = -f.x; out.m[6] = -f.y; out.m[10] = -f.z; out.m[14] = Vec3::dot(f, eye);
        out.m[3] = 0.0f; out.m[7] = 0.0f; out.m[11] = 0.0f; out.m[15] = 1.0f;
        return out;
    }

    Mat4 operator*(const Mat4& b) const noexcept {
        Mat4 res{};
        for (int c = 0; c < 4; ++c) {
            for (int r = 0; r < 4; ++r) {
                res.m[c * 4 + r] =
                    m[0 * 4 + r] * b.m[c * 4 + 0] +
                    m[1 * 4 + r] * b.m[c * 4 + 1] +
                    m[2 * 4 + r] * b.m[c * 4 + 2] +
                    m[3 * 4 + r] * b.m[c * 4 + 3];
            }
        }
        return res;
    }

    Vec3 transform_point(const Vec3& p) const noexcept {
        return {
            m[0] * p.x + m[4] * p.y + m[8] * p.z + m[12],
            m[1] * p.x + m[5] * p.y + m[9] * p.z + m[13],
            m[2] * p.x + m[6] * p.y + m[10] * p.z + m[14],
        };
    }
};

struct Aabb {
    Vec3 min{0.0f, 0.0f, 0.0f};
    Vec3 max{0.0f, 0.0f, 0.0f};

    constexpr bool overlaps(const Aabb& o) const noexcept {
        return (min.x <= o.max.x && max.x >= o.min.x) &&
               (min.y <= o.max.y && max.y >= o.min.y) &&
               (min.z <= o.max.z && max.z >= o.min.z);
    }

    constexpr Vec3 center() const noexcept { return (min + max) * 0.5f; }
    constexpr Vec3 extents() const noexcept { return (max - min) * 0.5f; }
};

struct Ray {
    Vec3 origin;
    Vec3 direction; // normalized
};

inline bool is_finite(float v) noexcept { return std::isfinite(v); }
inline bool is_finite(const Vec3& v) noexcept {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}
inline bool is_finite(const Quat& q) noexcept {
    return std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z) && std::isfinite(q.w);
}

} // namespace moonlite
