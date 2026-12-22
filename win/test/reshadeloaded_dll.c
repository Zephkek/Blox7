#ifdef RESHADE
__declspec(dllexport) const char* ReShadeVersion = "6.9.1";
#endif

int __stdcall DllMain(void* module, unsigned reason, void* reserved) {
  (void)module;
  (void)reason;
  (void)reserved;
  return 1;
}
