package dev.nxnative.android;

/**
 * Prepare's "no shaders step" profile flag on the JVM, driven by dm/tools/tests/test_android_no_shader_step.py (a stub BuildConfig with three made-up profiles: one
 * with the flag in its column, one with the column empty, one whose line ends before it). Prints "ok" when Profile.parse reads it and ShaderLibs.noShaderStep answers by it
 */
public final class NoShaderStepJvmTest {
    static void check(boolean ok, String what) { if (!ok) throw new AssertionError(what); }

    public static void main(String[] a) {
        check(ShaderLibs.noShaderStep("0400FFFF00000001"), "the flagged profile has no shaders step");
        check(!ShaderLibs.noShaderStep("0400FFFF00000002"), "a profile with the column empty keeps it");
        check(!ShaderLibs.noShaderStep("0400FFFF00000003"), "a profile line from before the column keeps it");
        check(!ShaderLibs.noShaderStep("0400FFFF00000004"), "a game with no profile keeps it");
        check(!ShaderLibs.noShaderStep(null), "no title");
        check(ShaderLibs.layerCovers("0400FFFF00000001", null), "the layer still covers the flagged game (Play is not held back)");
        System.out.println("ok");
    }
}
