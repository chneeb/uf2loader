
enum uf2_result_e {
  UF2_LOADED = 0,
  UF2_WRONG_PLATFORM,
  UF2_BAD,
  UF2_UNKNOWN,
};


enum uf2_result_e load_application_from_uf2(const char *filename);

// After UF2_UNKNOWN: what failed, for the status bar ("" if not known)
const char *uf2_last_error(void);

