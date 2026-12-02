#pragma once

#import <Foundation/Foundation.h>
#include <stdio.h>

typedef int (*CRProbeRunnerPinsBinder)(const char *, const char *, const char *);

// Read the install-time record. The probe binder validates the digest values
// and owns publication; this reader never consults the live engine identity.
static inline int CRProbeReadRunnerIdentityRecord(const char *appDir, CRProbeRunnerPinsBinder bindPins) {
    if (appDir == NULL || bindPins == NULL) return -1;
    NSString *directory = [NSString stringWithUTF8String:appDir];
    NSString *path = [directory stringByAppendingPathComponent:@"firstlight/runner_identity.json"];
    if (path == nil) return -1;
    FILE *file = fopen(path.fileSystemRepresentation, "rb");
    if (file == NULL) return -1;

    unsigned char bytes[16 * 1024];
    const size_t length = fread(bytes, 1, sizeof(bytes), file);
    const BOOL complete = fgetc(file) == EOF && !ferror(file);
    fclose(file);
    if (length == 0 || !complete) return -1;

    NSData *data = [NSData dataWithBytes:bytes length:length];
    id root = [NSJSONSerialization JSONObjectWithData:data options:0 error:NULL];
    if (![root isKindOfClass:[NSDictionary class]]) return -1;
    NSDictionary *record = (NSDictionary *)root;
    id schema = record[@"schema"];
    id scheme = record[@"image_digest_scheme"];
    id libg = record[@"libg_sha256"];
    id fingerprint = record[@"content_fingerprint_sha256"];
    id assets = record[@"content_assets_sha256"];
    if (![@"firstlight-runner-identity.v1" isEqual:schema] ||
        ![@"macho-signature-excluded-sha256-v1" isEqual:scheme] ||
        ![libg isKindOfClass:[NSString class]] ||
        ![fingerprint isKindOfClass:[NSString class]] ||
        ![assets isKindOfClass:[NSString class]]) return -1;

    return bindPins([(NSString *)libg UTF8String], [(NSString *)fingerprint UTF8String],
                    [(NSString *)assets UTF8String]);
}
