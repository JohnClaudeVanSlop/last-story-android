// Runs Python on the device, from the app's own library folder (Android runs programs from nowhere else): libkit_python.so MODULE ARGUMENTS...
// KIT is the unpacked kit: py/std.zip Python's own library, py/dyn its compiled parts, py/ours the translator and the disc reader (kit.py).
// Nothing from outside is looked at: no settings of the surroundings, no other folders.
#include <Python.h>
#include <cstdio>
#include <cstdlib>
#include <string>

int main(int argc, char** argv) {
    const char* kit = std::getenv("KIT");
    if (!kit || argc < 2) { std::fputs("usage: KIT=folder libkit_python.so module arguments\n", stderr); return 2; }
    PyPreConfig pre;
    PyPreConfig_InitIsolatedConfig(&pre);
    pre.utf8_mode = 1;
    PyStatus s = Py_PreInitialize(&pre);
    PyConfig c;
    PyConfig_InitIsolatedConfig(&c);
    c.write_bytecode = 0; c.site_import = 0; c.buffered_stdio = 0; c.parse_argv = 0;
    c.module_search_paths_set = 1;
    auto check = [&](PyStatus now) { if (PyStatus_Exception(now)) { PyConfig_Clear(&c); Py_ExitStatusException(now); } };
    check(s);
    for (const char* p : {"/py/ours", "/py/std.zip", "/py/dyn"}) {
        wchar_t* w = Py_DecodeLocale((std::string(kit) + p).c_str(), nullptr);
        if (!w) return 2;
        check(PyWideStringList_Append(&c.module_search_paths, w));
        PyMem_RawFree(w);
    }
    check(PyConfig_SetBytesString(&c, &c.run_module, argv[1]));
    check(PyConfig_SetBytesString(&c, &c.program_name, "python"));
    check(PyConfig_SetBytesArgv(&c, argc - 1, argv + 1));
    check(Py_InitializeFromConfig(&c));
    PyConfig_Clear(&c);
    return Py_RunMain();
}
