# Run with julia --project=/path/to/JulixBase.jl engine/tests/series_parity.jl
# The probe exists only inside this test's temporary library.
using JulixBase, Libdl, Random, Test

function compare_series(lookup)
    function native(t, y, hold, q, outside)
        mode = findfirst(==(outside), (:hold, :zero, :extrapolate, :repeat)) - 1
        refused = Ref{Cint}(0)
        value = ccall(lookup, Cdouble, (Ptr{Cdouble}, Ptr{Cdouble}, Csize_t, Cint, Cdouble, Cint, Ref{Cint}),
                      t, y, length(t), hold, q, mode, refused)
        refused[] == 0 || throw(ArgumentError("native table refused the query"))
        value
    end
    function compare(t, y, queries, modes = (:hold, :zero, :extrapolate, :repeat))
        for interpolation in (:linear, :hold)
            s = Series(t, y; interpolation)
            for outside in modes, q in queries
                c = native(t, y, interpolation == :hold, q, outside)
                julia = s(q; before = outside, after = outside)
                @test reinterpret(UInt64, c) == reinterpret(UInt64, julia)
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
    @testset "Series finite overflow against high precision" begin
        h = 0x1p1023
        function check(t, y, q, outside, expected)
            s = Series(t, y)
            c = native(t, y, false, q, outside)
            j = s(q; before = outside, after = outside)
            @test c === expected
            @test j === expected
            @test reinterpret(UInt64, c) == reinterpret(UInt64, j)
        end
        check([-h, -h/4], [0., 4.], h, :repeat, 8/3)
        check([h, 1.75h], [0., 8.], -h, :repeat, 8/3)
        check([-h, h], [0., 1.], 1.5h, :extrapolate, 1.25)
        check([-h, h], [0., 1.], -1.5h, :extrapolate, -0.25)
        check([-h, h], [-nextfloat(0.), 0.], 0., :hold, -0.)
        check([-h, -h/2, -h/2, -h/4], [0., 4., -0., Inf], h, :repeat, -0.)
        # Products of two binary64 differences can require over 4,000 bits.
        # Cover both ends, cancellation, subnormals and overflowing value spans.
        rng = Xoshiro(265)
        setprecision(BigFloat, 4608) do
            for _ in 1:128
                y = 16 .* randn(rng, 2)
                for (a, b, x, z, q) in ((-h, h, y..., h * (3rand(rng) - 1.5)),
                                        (0., 1., -h, h, 1.5rand(rng) - 0.25),
                                        (-h, h, -h, h, ldexp(randn(rng), rand(rng, -1074:1020))),
                                        (h/2, h, y..., -1.5h))
                    left, right, u, v, t = BigFloat.((a, b, x, z, q))
                    expected = Float64(u + (t - left) * (v - u) / (right - left))
                    check([a, b], [x, z], q, :extrapolate, expected)
                end
            end
        end
    end
    @testset "Series repeat refuses infinite endpoints" begin
        for (t, q) in (([-Inf, 1.], 3.), ([0., Inf], -1.)), interp in (:linear, :hold)
            y = [2., 4.]
            @test_throws ArgumentError native(t, y, interp == :hold, q, :repeat)
            s = Series(t, y; interpolation = interp)
            @test_throws ArgumentError s(q; before = :repeat, after = :repeat)
        end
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
    extern "C" double lookup(const double *t, const double *y, std::size_t n, int hold, double q, int mode, int *refused) {
        const auto m = static_cast<SeriesOutside>(mode);
        try {
            return table_at({t, t + n}, {y, y + n}, hold != 0, q, m, m);
        } catch (const std::invalid_argument&) {
            *refused = 1;
            return 0;
        }
    }
    """)
    cxx = get(ENV, "CXX", "c++")
    run(`$cxx -std=c++20 -O2 -ffp-contract=off -fPIC -shared -I$headers $src -o $lib`)
    dlopen(lib) do dll
        compare_series(dlsym(dll, :lookup))
    end
end
