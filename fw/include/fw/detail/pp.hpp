// Generated preprocessor helpers: comma-separated MAP for up to 24 arguments.
// Three independent sets (PP1 / PP2 / PP3) allow nesting (clauses -> ports -> port options)
// without a macro being disabled while it is still being expanded.
#pragma once

#define FW_PP_CAT(a, b) FW_PP_CAT_I(a, b)
#define FW_PP_CAT_I(a, b) a##b
#define FW_PP_STR(...) #__VA_ARGS__

// Compile error with a custom message, usable inside a macro expansion (GCC and Clang).
#define FW_PP_ERROR(msg) _Pragma(FW_PP_STR(GCC error msg))

// Keyword probing: FW_PP_CHECK(x) is 1 when x expands to FW_PP_PROBE, otherwise 0.
#define FW_PP_PROBE ~, 1
#define FW_PP_CHECK(...) FW_PP_CHECK_N(__VA_ARGS__, 0, )
#define FW_PP_CHECK_N(x, n, ...) n

#define FW_PP_IIF(c) FW_PP_IIF_CAT(FW_PP_IIF_, c)
#define FW_PP_IIF_CAT(a, b) a##b
#define FW_PP_IIF_0(t, f) f
#define FW_PP_IIF_1(t, f) t

#define FW_PP1_CAT(a, b) FW_PP1_CAT_I(a, b)
#define FW_PP1_CAT_I(a, b) a##b
#define FW_PP1_NARGS(...) \
    FW_PP1_NARGS_I(__VA_ARGS__, 24, 23, 22, 21, 20, 19, 18, 17, 16, 15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1)
#define FW_PP1_NARGS_I(_1, _2, _3, _4, _5, _6, _7, _8, _9, _10, _11, _12, _13, _14, _15, _16, _17, _18, _19, _20, _21, \
                       _22, _23, _24, n, ...)                                                                          \
    n
#define FW_PP1_MAP(m, ...) __VA_OPT__(FW_PP1_CAT(FW_PP1_MAP_, FW_PP1_NARGS(__VA_ARGS__))(m, __VA_ARGS__))
#define FW_PP1_MAP_1(m, a) m(a)
#define FW_PP1_MAP_2(m, a, ...) m(a), FW_PP1_MAP_1(m, __VA_ARGS__)
#define FW_PP1_MAP_3(m, a, ...) m(a), FW_PP1_MAP_2(m, __VA_ARGS__)
#define FW_PP1_MAP_4(m, a, ...) m(a), FW_PP1_MAP_3(m, __VA_ARGS__)
#define FW_PP1_MAP_5(m, a, ...) m(a), FW_PP1_MAP_4(m, __VA_ARGS__)
#define FW_PP1_MAP_6(m, a, ...) m(a), FW_PP1_MAP_5(m, __VA_ARGS__)
#define FW_PP1_MAP_7(m, a, ...) m(a), FW_PP1_MAP_6(m, __VA_ARGS__)
#define FW_PP1_MAP_8(m, a, ...) m(a), FW_PP1_MAP_7(m, __VA_ARGS__)
#define FW_PP1_MAP_9(m, a, ...) m(a), FW_PP1_MAP_8(m, __VA_ARGS__)
#define FW_PP1_MAP_10(m, a, ...) m(a), FW_PP1_MAP_9(m, __VA_ARGS__)
#define FW_PP1_MAP_11(m, a, ...) m(a), FW_PP1_MAP_10(m, __VA_ARGS__)
#define FW_PP1_MAP_12(m, a, ...) m(a), FW_PP1_MAP_11(m, __VA_ARGS__)
#define FW_PP1_MAP_13(m, a, ...) m(a), FW_PP1_MAP_12(m, __VA_ARGS__)
#define FW_PP1_MAP_14(m, a, ...) m(a), FW_PP1_MAP_13(m, __VA_ARGS__)
#define FW_PP1_MAP_15(m, a, ...) m(a), FW_PP1_MAP_14(m, __VA_ARGS__)
#define FW_PP1_MAP_16(m, a, ...) m(a), FW_PP1_MAP_15(m, __VA_ARGS__)
#define FW_PP1_MAP_17(m, a, ...) m(a), FW_PP1_MAP_16(m, __VA_ARGS__)
#define FW_PP1_MAP_18(m, a, ...) m(a), FW_PP1_MAP_17(m, __VA_ARGS__)
#define FW_PP1_MAP_19(m, a, ...) m(a), FW_PP1_MAP_18(m, __VA_ARGS__)
#define FW_PP1_MAP_20(m, a, ...) m(a), FW_PP1_MAP_19(m, __VA_ARGS__)
#define FW_PP1_MAP_21(m, a, ...) m(a), FW_PP1_MAP_20(m, __VA_ARGS__)
#define FW_PP1_MAP_22(m, a, ...) m(a), FW_PP1_MAP_21(m, __VA_ARGS__)
#define FW_PP1_MAP_23(m, a, ...) m(a), FW_PP1_MAP_22(m, __VA_ARGS__)
#define FW_PP1_MAP_24(m, a, ...) m(a), FW_PP1_MAP_23(m, __VA_ARGS__)

#define FW_PP2_CAT(a, b) FW_PP2_CAT_I(a, b)
#define FW_PP2_CAT_I(a, b) a##b
#define FW_PP2_NARGS(...) \
    FW_PP2_NARGS_I(__VA_ARGS__, 24, 23, 22, 21, 20, 19, 18, 17, 16, 15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1)
#define FW_PP2_NARGS_I(_1, _2, _3, _4, _5, _6, _7, _8, _9, _10, _11, _12, _13, _14, _15, _16, _17, _18, _19, _20, _21, \
                       _22, _23, _24, n, ...)                                                                          \
    n
#define FW_PP2_MAP(m, ...) __VA_OPT__(FW_PP2_CAT(FW_PP2_MAP_, FW_PP2_NARGS(__VA_ARGS__))(m, __VA_ARGS__))
#define FW_PP2_MAP_1(m, a) m(a)
#define FW_PP2_MAP_2(m, a, ...) m(a), FW_PP2_MAP_1(m, __VA_ARGS__)
#define FW_PP2_MAP_3(m, a, ...) m(a), FW_PP2_MAP_2(m, __VA_ARGS__)
#define FW_PP2_MAP_4(m, a, ...) m(a), FW_PP2_MAP_3(m, __VA_ARGS__)
#define FW_PP2_MAP_5(m, a, ...) m(a), FW_PP2_MAP_4(m, __VA_ARGS__)
#define FW_PP2_MAP_6(m, a, ...) m(a), FW_PP2_MAP_5(m, __VA_ARGS__)
#define FW_PP2_MAP_7(m, a, ...) m(a), FW_PP2_MAP_6(m, __VA_ARGS__)
#define FW_PP2_MAP_8(m, a, ...) m(a), FW_PP2_MAP_7(m, __VA_ARGS__)
#define FW_PP2_MAP_9(m, a, ...) m(a), FW_PP2_MAP_8(m, __VA_ARGS__)
#define FW_PP2_MAP_10(m, a, ...) m(a), FW_PP2_MAP_9(m, __VA_ARGS__)
#define FW_PP2_MAP_11(m, a, ...) m(a), FW_PP2_MAP_10(m, __VA_ARGS__)
#define FW_PP2_MAP_12(m, a, ...) m(a), FW_PP2_MAP_11(m, __VA_ARGS__)
#define FW_PP2_MAP_13(m, a, ...) m(a), FW_PP2_MAP_12(m, __VA_ARGS__)
#define FW_PP2_MAP_14(m, a, ...) m(a), FW_PP2_MAP_13(m, __VA_ARGS__)
#define FW_PP2_MAP_15(m, a, ...) m(a), FW_PP2_MAP_14(m, __VA_ARGS__)
#define FW_PP2_MAP_16(m, a, ...) m(a), FW_PP2_MAP_15(m, __VA_ARGS__)
#define FW_PP2_MAP_17(m, a, ...) m(a), FW_PP2_MAP_16(m, __VA_ARGS__)
#define FW_PP2_MAP_18(m, a, ...) m(a), FW_PP2_MAP_17(m, __VA_ARGS__)
#define FW_PP2_MAP_19(m, a, ...) m(a), FW_PP2_MAP_18(m, __VA_ARGS__)
#define FW_PP2_MAP_20(m, a, ...) m(a), FW_PP2_MAP_19(m, __VA_ARGS__)
#define FW_PP2_MAP_21(m, a, ...) m(a), FW_PP2_MAP_20(m, __VA_ARGS__)
#define FW_PP2_MAP_22(m, a, ...) m(a), FW_PP2_MAP_21(m, __VA_ARGS__)
#define FW_PP2_MAP_23(m, a, ...) m(a), FW_PP2_MAP_22(m, __VA_ARGS__)
#define FW_PP2_MAP_24(m, a, ...) m(a), FW_PP2_MAP_23(m, __VA_ARGS__)

#define FW_PP3_CAT(a, b) FW_PP3_CAT_I(a, b)
#define FW_PP3_CAT_I(a, b) a##b
#define FW_PP3_NARGS(...) \
    FW_PP3_NARGS_I(__VA_ARGS__, 24, 23, 22, 21, 20, 19, 18, 17, 16, 15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1)
#define FW_PP3_NARGS_I(_1, _2, _3, _4, _5, _6, _7, _8, _9, _10, _11, _12, _13, _14, _15, _16, _17, _18, _19, _20, _21, \
                       _22, _23, _24, n, ...)                                                                          \
    n
#define FW_PP3_MAP(m, ...) __VA_OPT__(FW_PP3_CAT(FW_PP3_MAP_, FW_PP3_NARGS(__VA_ARGS__))(m, __VA_ARGS__))
#define FW_PP3_MAP_1(m, a) m(a)
#define FW_PP3_MAP_2(m, a, ...) m(a), FW_PP3_MAP_1(m, __VA_ARGS__)
#define FW_PP3_MAP_3(m, a, ...) m(a), FW_PP3_MAP_2(m, __VA_ARGS__)
#define FW_PP3_MAP_4(m, a, ...) m(a), FW_PP3_MAP_3(m, __VA_ARGS__)
#define FW_PP3_MAP_5(m, a, ...) m(a), FW_PP3_MAP_4(m, __VA_ARGS__)
#define FW_PP3_MAP_6(m, a, ...) m(a), FW_PP3_MAP_5(m, __VA_ARGS__)
#define FW_PP3_MAP_7(m, a, ...) m(a), FW_PP3_MAP_6(m, __VA_ARGS__)
#define FW_PP3_MAP_8(m, a, ...) m(a), FW_PP3_MAP_7(m, __VA_ARGS__)
#define FW_PP3_MAP_9(m, a, ...) m(a), FW_PP3_MAP_8(m, __VA_ARGS__)
#define FW_PP3_MAP_10(m, a, ...) m(a), FW_PP3_MAP_9(m, __VA_ARGS__)
#define FW_PP3_MAP_11(m, a, ...) m(a), FW_PP3_MAP_10(m, __VA_ARGS__)
#define FW_PP3_MAP_12(m, a, ...) m(a), FW_PP3_MAP_11(m, __VA_ARGS__)
#define FW_PP3_MAP_13(m, a, ...) m(a), FW_PP3_MAP_12(m, __VA_ARGS__)
#define FW_PP3_MAP_14(m, a, ...) m(a), FW_PP3_MAP_13(m, __VA_ARGS__)
#define FW_PP3_MAP_15(m, a, ...) m(a), FW_PP3_MAP_14(m, __VA_ARGS__)
#define FW_PP3_MAP_16(m, a, ...) m(a), FW_PP3_MAP_15(m, __VA_ARGS__)
#define FW_PP3_MAP_17(m, a, ...) m(a), FW_PP3_MAP_16(m, __VA_ARGS__)
#define FW_PP3_MAP_18(m, a, ...) m(a), FW_PP3_MAP_17(m, __VA_ARGS__)
#define FW_PP3_MAP_19(m, a, ...) m(a), FW_PP3_MAP_18(m, __VA_ARGS__)
#define FW_PP3_MAP_20(m, a, ...) m(a), FW_PP3_MAP_19(m, __VA_ARGS__)
#define FW_PP3_MAP_21(m, a, ...) m(a), FW_PP3_MAP_20(m, __VA_ARGS__)
#define FW_PP3_MAP_22(m, a, ...) m(a), FW_PP3_MAP_21(m, __VA_ARGS__)
#define FW_PP3_MAP_23(m, a, ...) m(a), FW_PP3_MAP_22(m, __VA_ARGS__)
#define FW_PP3_MAP_24(m, a, ...) m(a), FW_PP3_MAP_23(m, __VA_ARGS__)

// FW_PP3_SEQ: like FW_PP3_MAP but without separators (used for checks emitted before a port)
#define FW_PP3_SEQ(m, ...) __VA_OPT__(FW_PP3_CAT(FW_PP3_SEQ_, FW_PP3_NARGS(__VA_ARGS__))(m, __VA_ARGS__))
#define FW_PP3_SEQ_1(m, a) m(a)
#define FW_PP3_SEQ_2(m, a, ...) m(a) FW_PP3_SEQ_1(m, __VA_ARGS__)
#define FW_PP3_SEQ_3(m, a, ...) m(a) FW_PP3_SEQ_2(m, __VA_ARGS__)
#define FW_PP3_SEQ_4(m, a, ...) m(a) FW_PP3_SEQ_3(m, __VA_ARGS__)
#define FW_PP3_SEQ_5(m, a, ...) m(a) FW_PP3_SEQ_4(m, __VA_ARGS__)
#define FW_PP3_SEQ_6(m, a, ...) m(a) FW_PP3_SEQ_5(m, __VA_ARGS__)
#define FW_PP3_SEQ_7(m, a, ...) m(a) FW_PP3_SEQ_6(m, __VA_ARGS__)
#define FW_PP3_SEQ_8(m, a, ...) m(a) FW_PP3_SEQ_7(m, __VA_ARGS__)
#define FW_PP3_SEQ_9(m, a, ...) m(a) FW_PP3_SEQ_8(m, __VA_ARGS__)
#define FW_PP3_SEQ_10(m, a, ...) m(a) FW_PP3_SEQ_9(m, __VA_ARGS__)
#define FW_PP3_SEQ_11(m, a, ...) m(a) FW_PP3_SEQ_10(m, __VA_ARGS__)
#define FW_PP3_SEQ_12(m, a, ...) m(a) FW_PP3_SEQ_11(m, __VA_ARGS__)
#define FW_PP3_SEQ_13(m, a, ...) m(a) FW_PP3_SEQ_12(m, __VA_ARGS__)
#define FW_PP3_SEQ_14(m, a, ...) m(a) FW_PP3_SEQ_13(m, __VA_ARGS__)
#define FW_PP3_SEQ_15(m, a, ...) m(a) FW_PP3_SEQ_14(m, __VA_ARGS__)
#define FW_PP3_SEQ_16(m, a, ...) m(a) FW_PP3_SEQ_15(m, __VA_ARGS__)
#define FW_PP3_SEQ_17(m, a, ...) m(a) FW_PP3_SEQ_16(m, __VA_ARGS__)
#define FW_PP3_SEQ_18(m, a, ...) m(a) FW_PP3_SEQ_17(m, __VA_ARGS__)
#define FW_PP3_SEQ_19(m, a, ...) m(a) FW_PP3_SEQ_18(m, __VA_ARGS__)
#define FW_PP3_SEQ_20(m, a, ...) m(a) FW_PP3_SEQ_19(m, __VA_ARGS__)
#define FW_PP3_SEQ_21(m, a, ...) m(a) FW_PP3_SEQ_20(m, __VA_ARGS__)
#define FW_PP3_SEQ_22(m, a, ...) m(a) FW_PP3_SEQ_21(m, __VA_ARGS__)
#define FW_PP3_SEQ_23(m, a, ...) m(a) FW_PP3_SEQ_22(m, __VA_ARGS__)
#define FW_PP3_SEQ_24(m, a, ...) m(a) FW_PP3_SEQ_23(m, __VA_ARGS__)

// FW_CSTR("name"): a port / handler name as a type (::fw::detail::cstr<'n','a','m','e'>), so that USES / EMITS
// can be resolved and checked at compile time. Names are limited to 32 characters.
#define FW_CSTR(s)                                                                                    \
    typename ::fw::detail::checked_name<                                                              \
        sizeof(s) <= 33,                                                                              \
        typename ::fw::detail::trim<                                                                  \
            ::fw::detail::cstr<>, ::fw::detail::char_at(s, 0), ::fw::detail::char_at(s, 1),           \
            ::fw::detail::char_at(s, 2), ::fw::detail::char_at(s, 3), ::fw::detail::char_at(s, 4),    \
            ::fw::detail::char_at(s, 5), ::fw::detail::char_at(s, 6), ::fw::detail::char_at(s, 7),    \
            ::fw::detail::char_at(s, 8), ::fw::detail::char_at(s, 9), ::fw::detail::char_at(s, 10),   \
            ::fw::detail::char_at(s, 11), ::fw::detail::char_at(s, 12), ::fw::detail::char_at(s, 13), \
            ::fw::detail::char_at(s, 14), ::fw::detail::char_at(s, 15), ::fw::detail::char_at(s, 16), \
            ::fw::detail::char_at(s, 17), ::fw::detail::char_at(s, 18), ::fw::detail::char_at(s, 19), \
            ::fw::detail::char_at(s, 20), ::fw::detail::char_at(s, 21), ::fw::detail::char_at(s, 22), \
            ::fw::detail::char_at(s, 23), ::fw::detail::char_at(s, 24), ::fw::detail::char_at(s, 25), \
            ::fw::detail::char_at(s, 26), ::fw::detail::char_at(s, 27), ::fw::detail::char_at(s, 28), \
            ::fw::detail::char_at(s, 29), ::fw::detail::char_at(s, 30), ::fw::detail::char_at(s, 31)>::type>::type
