// flshell_install.m — the dylib constructor.
//
// Loaded by the client's own LC_LOAD_DYLIB (`@loader_path/Frameworks/libflshell.dylib`),
// this constructor runs during dyld image initialisation (before the client's
// `main`). It only *schedules* the product face: flshell_install() attaches the
// overlay UIWindow once the client's key window exists. It never blocks dyld.

#import <Foundation/Foundation.h>

extern void flshell_install(void);

__attribute__((constructor))
static void flshell_boot(void) {
    flshell_install();
}
