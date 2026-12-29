// The game's own library (WIIKIT_SPLIT): this file and the generated code. The one name the runtime asks for.
#define WIIKIT_PART 1
#include "part.h"
extern "C" __attribute__((visibility("default"))) const GamePart wiikit_game_part;
extern "C" const GamePart wiikit_game_part = {GAME_PART, g_ppc_funcs, &g_ppc_nfuncs, g_ppc_untaken, g_ppc_hooks, g_ppc_symbols,
    g_ppc_resumes, &g_ppc_nresumes, g_rso_modules, &g_rso_nmodules, g_rso_base};
