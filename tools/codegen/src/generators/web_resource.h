#ifndef BB_CODEGEN_WEB_RESOURCE_H
#define BB_CODEGEN_WEB_RESOURCE_H
#include "manifest.h"
extern const bb_codegen_generator_t bb_codegen_web_resource_generator;

/* Project-aware entry points used by the CLI after IR dependency resolution.
 * schema_manifest is the resolved persist.schema manifest for this resource. */
int bb_codegen_web_resource_generate_project(bb_json_t *manifest,
                                             bb_json_t *schema_manifest,
                                             const char *manifest_path,
                                             const char *out_dir);
int bb_codegen_web_resource_check_project(bb_json_t *manifest,
                                          bb_json_t *schema_manifest,
                                          const char *manifest_path,
                                          const char *out_dir);
#endif
