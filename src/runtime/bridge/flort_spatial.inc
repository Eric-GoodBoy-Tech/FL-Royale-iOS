// Stages use external weights from the already verified sibling ONNX export.
// The product assembler reads this table to verify and stage the same files.
static const struct { const char *name; const char *sha; } spatial_files[] = {
    {"play_front.onnx", "8bd252f86f8ded2a5c076f62f4e7c0afd217f9be6d61578941d80bf09b93f84e"},
    {"play_spatial.onnx", "698ee50c3b57c370e7d3c72198bb14c3af506d4dc528f679d4980671f3994606"},
    {"play_attention.onnx", "0fa4c44cb6decfb242efaf04044f0b4a89ec64a4310d1b13328a4ba93c2609de"},
    {"play_back.onnx", "9a939cfd4032843d7f05c7d874a6cf22ea558f36dd0c9c0cdbe592b5d144cf2f"},
    {"review_front.onnx", "665364c1097b90fe376ccc797b1c9864b813478e36af1ccd4ec9a224df162d91"},
    {"review_spatial.onnx", "24c6304a3001274cf0d04b744a37bb08a086ab7a2db401c8340bbd825dfde4d4"},
    {"review_attention.onnx", "db7e47ae291918e23498340447044367d18f083601f655003b5d419186e0ea62"},
    {"review_back.onnx", "c18d46349a4cc58a4f200aed9229b587082ff2fae1efa006db92a97a4cac279f"},
    {"play_joint.onnx", "b356a9fd37909b049402c9f3a1056663392d8d870d4f11ce7d399f20f9956152"},
};

static int spatial_offset(const flort_policy *policy) {
    if (policy->input_count != 92 || !policy->model_sha256) return -1;
    const char *base = strrchr(policy->model_path, '/');
    if (!base) return -1;
    if (!strcmp(base+1, "v4_everlight_fullshape_uint8_embedded.onnx") &&
        !strcmp(policy->model_sha256, "3fb45b44fd576e0f6efa00f91a7a4d34d7e2fb9de819fb7fea1f9a0338c71850")) return 0;
    if (!strcmp(base+1, "v4_everlight_replay_value.onnx") &&
        !strcmp(policy->model_sha256, "db2cf8122b008ba8eb4683cf52a4fb1e04f89d72d4e41932d7100f229d31f484")) return 4;
    return -1;
}

static int spatial_open(flort_policy *policy, int offset, int coreml, char *error, size_t error_len) {
    NSString *root = [NSString stringWithUTF8String:policy->model_path].stringByDeletingLastPathComponent;
    // Do not keep each CPU pool
    // spinning while the next session or the GPU owns the work.
    OrtStatus *config = g_api->AddSessionConfigEntry(policy->options, "session.intra_op.allow_spinning", "0");
    if (config) {
        flort_format_status("Spatial CPU configuration failed", config, error, error_len);
        return 0;
    }
    OrtSession **sessions[] = {&policy->front, &policy->spatial, &policy->attention, &policy->session};
    for (int i = 0; i < 4; ++i) {
        int file_index = (offset == 0 && i == 3 && policy->output_count == 10) ? 8 : offset + i;
        NSString *file = [root stringByAppendingPathComponent:
            [NSString stringWithUTF8String:spatial_files[file_index].name]];
        char actual[65];
        if (!flort_file_sha256(file.fileSystemRepresentation, actual, error, error_len)) return 0;
        if (strcmp(actual, spatial_files[file_index].sha)) {
            snprintf(error, error_len, "Spatial graph checksum mismatch: %s", spatial_files[file_index].name);
            return 0;
        }
        OrtSessionOptions *gpu = NULL;
        OrtStatus *status = NULL;
        if (i == 1 && coreml) {
            const char *keys[] = {"MLComputeUnits", "ModelFormat"};
            const char *values[] = {"CPUAndGPU", "MLProgram"};
            status = g_api->CloneSessionOptions(policy->options, &gpu);
            if (!status) status = g_api->SetIntraOpNumThreads(gpu, 1);
            if (!status) status = g_api->SessionOptionsAppendExecutionProvider(gpu, "CoreML", keys, values, 2);
        }
        if (!status) status = g_api->CreateSession(g_env, file.fileSystemRepresentation,
                                                    gpu ? gpu : policy->options, sessions[i]);
        if (gpu) g_api->ReleaseSessionOptions(gpu);
        if (status) {
            flort_format_status("Spatial graph load failed", status, error, error_len);
            return 0;
        }
    }
    OrtAllocator *allocator = NULL;
    size_t count = 0;
    OrtStatus *status = g_api->GetAllocatorWithDefaultOptions(&allocator);
    if (!status) status = g_api->SessionGetInputCount(policy->session, &count);
    memset(policy->tail_input, 0, sizeof(policy->tail_input));
    for (size_t i = 0; !status && i < count; ++i) {
        char *name = NULL;
        status = g_api->SessionGetInputName(policy->session, i, allocator, &name);
        if (status) break;
        for (size_t j = 0; j < policy->input_count; ++j)
            if (!strcmp(name, policy->input_onnx_names[j])) policy->tail_input[j] = 1;
        status = g_api->AllocatorFree(allocator, name);
    }
    if (status) {
        flort_format_status("Spatial input lookup failed", status, error, error_len);
        return 0;
    }
    return 1;
}

// Both lanes borrow immutable, disjoint views of the same observation. No
// work escapes dispatch_apply_f, including when either ORT session fails.
typedef struct {
    OrtSession *session;
    const char *const *names;
    const OrtValue *const *inputs;
    size_t count;
    const char *const *output_names;
    OrtValue **results;
    size_t output_count;
    OrtStatus *error;
} SpatialLane;

static void spatial_lane(void *context, size_t lane) {
    SpatialLane *job = (SpatialLane *)context + lane;
    @autoreleasepool {
        job->error = g_api->Run(job->session, NULL, job->names, job->inputs, job->count,
                                job->output_names, job->output_count, job->results);
    }
}

static OrtStatus *spatial_run(flort_policy *policy, const OrtValue **feeds, OrtValue **outputs) {
    static const char *const names[] = {
        "cat_25", "_to_copy_8", "_to_copy_10", "_to_copy_11", "_to_copy_12", "_to_copy_13",
        "_to_copy_14", "_to_copy_15", "mul_3", "mul_12", "cat_12",
        "cat_13", "masked_fill_1", "masked_fill_2", "masked_fill_3", "masked_fill_4"
    };
    static const char *const encoded[] = {
        "add_100", "layer_norm_21", "select_33", "slice_12", "slice_13"
    };
    // cat_12 is both the attention mask and an input of the final decoder.
    enum { PREFIX = sizeof(names)/sizeof(*names), MASK = 10,
           ENCODED = sizeof(encoded)/sizeof(*encoded), INPUTS = 92 };
    OrtValue *prefix[PREFIX] = {0}, *features[ENCODED] = {0};
    OrtStatus *status = g_api->Run(policy->front, NULL, policy->input_onnx_names,
                                  feeds, policy->input_count, names, PREFIX, prefix);
    if (!status) {
        const OrtValue *borrowed[PREFIX];
        for (int i = 0; i < PREFIX; ++i) borrowed[i] = prefix[i];
        SpatialLane jobs[] = {
            {policy->spatial, names, borrowed, 1, encoded, features, 1, NULL},
            {policy->attention, names + MASK, borrowed + MASK, PREFIX - MASK,
             encoded + 1, features + 1, ENCODED - 1, NULL}
        };
        dispatch_apply_f(2, DISPATCH_APPLY_AUTO, jobs, spatial_lane);
        status = jobs[0].error ? jobs[0].error : jobs[1].error;
        if (jobs[0].error && jobs[1].error) g_api->ReleaseStatus(jobs[1].error);
    }
    if (!status) {
        const OrtValue *values[ENCODED + MASK + INPUTS];
        const char *keys[ENCODED + MASK + INPUTS];
        size_t count = 0;
        for (int i = 0; i < ENCODED; ++i) {
            keys[count] = encoded[i];
            values[count++] = features[i];
        }
        for (int i = 1; i <= MASK; ++i) {
            keys[count] = names[i];
            values[count++] = prefix[i];
        }
        for (size_t i = 0; i < policy->input_count; ++i) {
            if (!policy->tail_input[i]) continue;
            keys[count] = policy->input_onnx_names[i];
            values[count++] = feeds[i];
        }
        status = g_api->Run(policy->session, NULL, keys, values, count,
                            policy->output_onnx_names, policy->output_count, outputs);
    }
    for (int i = 0; i < ENCODED; ++i) if (features[i]) g_api->ReleaseValue(features[i]);
    for (int i = 0; i < PREFIX; ++i) if (prefix[i]) g_api->ReleaseValue(prefix[i]);
    return status;
}
