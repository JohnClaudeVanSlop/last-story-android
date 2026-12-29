// The recompiled game's tables, as the runtime reads them. Usually both are linked into one program. With WIIKIT_SPLIT the
// game is a library of its own (part.cpp and the generated code), loaded from a file as the program starts: so the runtime
// can be handed on without the game. The game's library finds the runtime's names in ppc.h by the runtime's own library.
#pragma once
#include "ppc.h"
#include <cstddef>
#include <string>

struct GamePart {
    uint32_t version;
    const PPCFuncEntry* funcs; const size_t* nfuncs;
    const uint32_t* untaken;
    const PPCHook* hooks;
    const PPCSymbol* symbols;
    const PPCResume* resumes; const size_t* nresumes;
    const RsoModule* modules; const size_t* nmodules; uint32_t* rso_base;
};
constexpr uint32_t GAME_PART = 1;                     // one up when PPCContext, ppc.h's names or this table change

#if defined(WIIKIT_SPLIT) && !defined(WIIKIT_PART)
extern const GamePart* g_part;
std::string part_load(const std::string& file);       // "" if it is in, else why not
#define g_ppc_funcs (g_part->funcs)
#define g_ppc_nfuncs (*g_part->nfuncs)
#define g_ppc_untaken (g_part->untaken)
#define g_ppc_hooks (g_part->hooks)
#define g_ppc_symbols (g_part->symbols)
#define g_ppc_resumes (g_part->resumes)
#define g_ppc_nresumes (*g_part->nresumes)
#define g_rso_modules (g_part->modules)
#define g_rso_nmodules (*g_part->nmodules)
#define g_rso_base (g_part->rso_base)
#else
extern const PPCFuncEntry g_ppc_funcs[];
extern const size_t g_ppc_nfuncs;
extern const uint32_t g_ppc_untaken[];                // (table.cpp) no call through a pointer reaches these, says recomp/whole.py; 0 at the end
extern const PPCHook g_ppc_hooks[];
extern const PPCSymbol g_ppc_symbols[];
extern const PPCResume g_ppc_resumes[];
extern const size_t g_ppc_nresumes;
extern const RsoModule g_rso_modules[];
extern const size_t g_rso_nmodules;
extern uint32_t g_rso_base[];
#endif
