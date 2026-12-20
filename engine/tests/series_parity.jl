# Run with julia --project=/path/to/JulixBase.jl engine/tests/series_parity.jl
# The probe exists only inside this test's temporary library.
using JulixBase, Libdl, Random, Test

function compare_series(lookup)
    function compare(t, y, queries, modes = (:hold, :zero, :extrapolate, :repeat))
        for interpolation in (:linear, :hold)
            s = Series(t, y; interpolation)
            for outside in modes, q in queries
                mode = findfirst(==(outside), (:hold, :zero, :extrapolate, :repeat)) - 1
                native = ccall(lookup, Cdouble, (Ptr{Cdouble}, Ptr{Cdouble}, Csize_t, Cint, Cdouble, Cint),
                               t, y, length(t), interpolation == :hold, q, mode)
                julia = s(q; before = outside, after = outside)
                @test reinterpret(UInt64, native) == reinterpret(UInt64, julia)
            end
        end
    end

    @testset "Series exact samples and events" begin
        for y in ([1., -0., 2.], [1., -1e308, 1e308], [1., 2., NaN], [1., 2., Inf],
                  [1., reinterpret(Float64, 0x7ff8000000000123), 2.])
            compare([0., 1., 2.], y, [1., 3., -1.], (:repeat,))
        end
        for z in (-0., 0.)
            queries = [prevfloat(z), z, -z, nextfloat(z), -2., 2., NaN]
            compare([-1., z, 1.], [1., 2., 3.], queries)
            compare([-1., z, z, 1.], [1., 2., 4., 8.], queries)
            compare([-1., z, -z, 1.], [1., 2., 4., 8.], queries)
            compare([z, z, 1., 1.], [1., 2., 4., 8.], queries)
        end
    end
    @testset "Series extreme repeats" begin
        h = 0x1p1023
        for (t, q) in (([-h, -h/4], h), ([h, 1.75h], -h), ([-h, -h/2], h), ([h, 1.5h], -h),
                       ([-h, h], 1.5h), ([-h, h], -1.5h), ([-h, nextfloat(-h)], h))
            compare(t, [0., 1.], [prevfloat(q), q, nextfloat(q)], (:repeat,))
        end
        knot = nextfloat(-1.25h)
        compare([-1.75h, knot, knot, -1.], [1., 2., 4., 8.], [nextfloat(h/2)], (:repeat,))
        compare([-h, -1., -1., 1.], [0., 1., 2., 3.], [h], (:repeat,))
        compare([-h, -h/2, -h/2, -h/4], [0., 1., 2., 3.], [prevfloat(h), h, nextfloat(h)], (:repeat,))
        compare([h, 1.25h, 1.25h, 1.75h], [0., 1., 2., 3.], [prevfloat(-h), -h, nextfloat(-h)], (:repeat,))
    end
    @testset "Series ordinary rounding" begin
        rng = Xoshiro(547)
        for _ in 1:128
            t = sort!(randn(rng, 8))
            t[5] = t[4]
            compare(t, randn(rng, 8), vcat(t, prevfloat.(t), nextfloat.(t), 3randn(rng, 32)))
        end
    end
end

mktempdir() do dir
    src = joinpath(dir, "table.cpp")
    lib = joinpath(dir, "table." * Libdl.dlext)
    headers = joinpath(@__DIR__, "..", "toolkit", "src", "base")
    write(src, raw"""
    #include "series_shared.hpp"
    using namespace paperboat::toolkit;
    extern "C" double lookup(const double *t, const double *y, std::size_t n, int hold, double q, int mode) {
        const auto m = static_cast<SeriesOutside>(mode);
        return table_at({t, t + n}, {y, y + n}, hold != 0, q, m, m);
    }
    """)
    cxx = get(ENV, "CXX", "c++")
    run(`$cxx -std=c++20 -O2 -ffp-contract=off -fPIC -shared -I$headers $src -o $lib`)
    dlopen(lib) do dll
        compare_series(dlsym(dll, :lookup))
    end
end
