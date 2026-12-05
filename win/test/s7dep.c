#if defined(S7_DEP_TOP)
__declspec(dllimport) int s7_dep_value(void);

__declspec(dllexport) int s7_dep_twice(void) {
    return 2 * s7_dep_value();
}
#elif defined(S7_DEP_REAL)
__declspec(dllexport) int s7_dep_real(void) {
    return 7;
}
#else
int s7_dep_forwarder;
#endif
