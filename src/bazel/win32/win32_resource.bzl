# Copyright 2010-2021, Google Inc.
# All rights reserved.
#
# Redistribution and use in source and binary forms, with or without
# modification, are permitted provided that the following conditions are
# met:
#
#     * Redistributions of source code must retain the above copyright
# notice, this list of conditions and the following disclaimer.
#     * Redistributions in binary form must reproduce the above
# copyright notice, this list of conditions and the following disclaimer
# in the documentation and/or other materials provided with the
# distribution.
#     * Neither the name of Google Inc. nor the names of its
# contributors may be used to endorse or promote products derived from
# this software without specific prior written permission.
#
# THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
# "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
# LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
# A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
# OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
# SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
# LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
# DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
# THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
# (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
# OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

"""A rule to embed Win32 resources and manifests."""

load("@bazel_skylib//lib:paths.bzl", "paths")
load("@rules_cc//cc:action_names.bzl", "C_COMPILE_ACTION_NAME")
load("@rules_cc//cc:find_cc_toolchain.bzl", "CC_TOOLCHAIN_TYPE", "find_cc_toolchain", "use_cc_toolchain")
load("@rules_cc//cc/common:cc_common.bzl", "cc_common")
load("@rules_cc//cc/common:cc_info.bzl", "CcInfo")

def _build_win_rc(ctx, resource_name, rc_file, resources, defines, codepage):
    """Compiles a *.rc file with clang-cl and llvm-rc.

    The *.rc file is first preprocessed with clang-cl in the same way as C++
    code, then compiled with llvm-rc. Although llvm-rc can also run the
    preprocessor by itself, it is not aware of the target platform nor how the
    C++ toolchain locates Windows SDK.

    Args:
      ctx: The rule context.
      resource_name: The name of the *.res file to be generated.
      rc_file: The *.rc file to be compiled.
      resources: Files to be referenced from the *.rc file.
      defines: Macros to be defined.
      codepage: The code page of the *.rc file.

    Returns:
      The generated *.res file.
    """
    cc_toolchain = find_cc_toolchain(ctx)
    if cc_toolchain.compiler != "clang-cl":
        fail("clang-cl toolchain is required to compile Win32 resources, but got: " + cc_toolchain.compiler)

    resource_file = ctx.actions.declare_file(resource_name)
    preprocessed_file = ctx.actions.declare_file(paths.replace_extension(resource_name, ".i"))

    includes = [
        path
        for path in [
            rc_file.dirname,
            ctx.label.package,
            ctx.var["BINDIR"],
            ctx.var["GENDIR"],
            "./",
        ]
        if path
    ]

    transitive_defines = []
    for resource in ctx.attr.resources:
        if CcInfo in resource:
            transitive_defines += resource[CcInfo].compilation_context.defines.to_list()

    copts_defines = [
        copt[2:]
        for copt in ctx.fragments.cpp.copts
        if copt.startswith(("-D", "/D"))
    ]

    feature_configuration = cc_common.configure_features(
        ctx = ctx,
        cc_toolchain = cc_toolchain,
        requested_features = ctx.features,
        # Included files do not need to be reported to stdout.
        unsupported_features = ctx.disabled_features + ["parse_showincludes"],
    )
    clang_cl = cc_common.get_tool_for_action(
        feature_configuration = feature_configuration,
        action_name = C_COMPILE_ACTION_NAME,
    )
    variables = cc_common.create_compile_variables(
        feature_configuration = feature_configuration,
        cc_toolchain = cc_toolchain,
        source_file = rc_file.path,
        output_file = preprocessed_file.path,
        user_compile_flags = [
            "/TC",  # Treat *.rc as a C source file.
            "-Wno-unused-command-line-argument",  # '/c' is not used with '/P'.
        ],
        include_directories = depset(includes),
        preprocessor_defines = depset(
            copts_defines + transitive_defines + defines + ["RC_INVOKED"] + ctx.attr.arch_defines,
        ),
        variables_extension = {
            "output_preprocess_file": preprocessed_file.path,
        },
    )

    preprocess_args = ctx.actions.args()
    preprocess_args.add_all(cc_common.get_memory_inefficient_command_line(
        feature_configuration = feature_configuration,
        action_name = C_COMPILE_ACTION_NAME,
        variables = variables,
    ))
    ctx.actions.run(
        inputs = depset([rc_file] + resources, transitive = [cc_toolchain.all_files]),
        outputs = [preprocessed_file],
        executable = clang_cl,
        arguments = [preprocess_args],
        env = cc_common.get_environment_variables(
            feature_configuration = feature_configuration,
            action_name = C_COMPILE_ACTION_NAME,
            variables = variables,
        ),
        mnemonic = "WindowsRcPreprocess",
        progress_message = "Preprocessing resources {}".format(rc_file.basename),
        toolchain = CC_TOOLCHAIN_TYPE,
    )

    args = ctx.actions.args()
    args.add("/no-preprocess")
    args.add_all(includes, format_each = "/I%s", uniquify = True)
    args.add(resource_file, format = "/fo%s")
    args.add(codepage, format = "/C%s")
    args.add(preprocessed_file)
    ctx.actions.run(
        inputs = [preprocessed_file] + resources,
        outputs = [resource_file],
        executable = ctx.executable._llvm_rc,
        arguments = [args],
        mnemonic = "WindowsRc",
        progress_message = "Compiling resources {0} to {1}".format(
            rc_file.basename,
            resource_file.basename,
        ),
        toolchain = None,
    )

    return resource_file

def _win32_res_rule_impl(ctx):
    rc_files = ctx.files.rc_files
    resources = ctx.files.resources
    manifests = ctx.files.manifests
    defines = ctx.attr.defines
    codepage = ctx.attr.codepage

    resource_files = []
    for rc_file in rc_files:
        resource_files.append(_build_win_rc(
            ctx = ctx,
            resource_name = paths.replace_extension(rc_file.path, ".res"),
            resources = resources,
            rc_file = rc_file,
            defines = defines,
            codepage = codepage,
        ))
    resource_file_provider = DefaultInfo(files = depset(resource_files))

    resource_link_flags = [res.path for res in resource_files]

    manifest_flags = []
    if len(manifests) > 0:
        manifest_flags.append("/MANIFEST:EMBED")
        for manifest in manifests:
            manifest_flags.append("/MANIFESTINPUT:{}".format(manifest.path))

    linker_input = cc_common.create_linker_input(
        owner = ctx.label,
        additional_inputs = depset(resource_files + manifests),
        user_link_flags = depset(resource_link_flags + manifest_flags),
    )
    linking_context = cc_common.create_linking_context(
        linker_inputs = depset([linker_input]),
    )
    return [
        resource_file_provider,
        CcInfo(linking_context = linking_context),
    ]

_win32_res_rule = rule(
    _win32_res_rule_impl,
    attrs = {
        "rc_files": attr.label_list(
            allow_files = [".rc"],
        ),
        "resources": attr.label_list(
            allow_files = True,
        ),
        "manifests": attr.label_list(
            allow_files = [".manifest"],
        ),
        "defines": attr.string_list(
            allow_empty = True,
            default = [],
            mandatory = False,
        ),
        "codepage": attr.int(
            default = 65001,  # UTF-8
            mandatory = False,
        ),
        "arch_defines": attr.string_list(
            default = [],
            mandatory = False,
        ),
        "_llvm_rc": attr.label(
            executable = True,
            cfg = "exec",
            allow_single_file = [".exe"],
            default = Label("@llvm_win//:bin/llvm-rc.exe"),
        ),
    },
    provides = [CcInfo],
    fragments = ["cpp"],
    toolchains = use_cc_toolchain(),
)

def windows_resource(name, **kwargs):
    _win32_res_rule(
        name = name,
        arch_defines = select({
            "@platforms//cpu:arm64": ["_ARM64_"],
            "@platforms//cpu:x86_64": ["_AMD64_"],
            "@platforms//cpu:x86_32": ["_X86_"],
            "//conditions:default": [],
        }),
        **kwargs
    )
