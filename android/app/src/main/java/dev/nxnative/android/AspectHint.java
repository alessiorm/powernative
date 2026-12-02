package dev.nxnative.android;

import java.util.function.Function;

/**
 * Game settings › Aspect ratio: which choice suits the screen the launcher is on, and the shape "Screen shape" gives a window. Driven by the game's profile (game.tsv aspect and
 * variant rows), never by a game or build ID; the start (GameActivity.settingsEnv) takes its Screen shape from {@link #screenShape} too, so the advice and the start agree.
 * The window is the launcher's own, with the same landscape lock the game window gets (GameActivity.fixedLandscape): advice only, since a foldable or a window of another size can
 * give the game a different shape. Pure Java: no Android classes (AspectHintJvmTest).
 */
final class AspectHint {
    private AspectHint() {}

    enum Kind {
        /** the game's own 16:9 picture suits the window (16:9-ish, or a wider window for a game whose Screen shape lays out tall shapes only) */
        SHIPPED,
        /** the window is of a native variant's shape and the pack has it: {@link Result#label} */
        NATIVE,
        /** the window is of a native variant's shape, the pack does not have it yet: it fits once the pack is updated */
        NATIVE_SOON,
        /** Screen shape fills the window (the host's camera follows it, or the pack's Screen shape variant) */
        SCREEN
    }

    static final class Result {
        final Kind kind;
        final String label;   // the variant's w:h label for NATIVE and NATIVE_SOON, else null
        Result(Kind kind, String label) { this.kind = kind; this.label = label; }
        /** The stored Aspect ratio choice this advice points at (Prefs.aspect): null = 16:9 as shipped. NATIVE_SOON points at the native choice too */
        String choice() { return kind == Kind.SCREEN ? ScreenShape.CHOICE : kind == Kind.SHIPPED ? null : label; }
    }

    /** Whether Screen shape lays out shapes taller than 16:9 only (a window of 16:9 or wider keeps 16:9): a variant labelled "screen" (loader.c shape_apply), or a host whose every aspect row is a tall ratio */
    static boolean tallOnly(Profile p) {
        if (p.aspectVariant(ScreenShape.CHOICE) != null) return true;
        if (p.cameraAspects.isEmpty()) return false;
        for (String r : p.cameraAspects.split(",")) if (r.trim().matches("[0-9]+:[0-9]+") && ScreenShape.tall(r.trim()) == null) return false;   // "screen" is not a ratio
        return true;
    }

    /** The w:h that Screen shape passes for a window (DM_VK_PICTURE_ASPECT), null when the game stays at 16:9 */
    static String screenShape(Profile p, int widthPx, int heightPx, boolean landscapeLocked) {
        String shape = ScreenShape.ratio(widthPx, heightPx, landscapeLocked);
        return tallOnly(p) ? ScreenShape.tall(shape) : shape;
    }

    /** Screen shape on a window wider than 16:9 for a game whose Screen shape variant lays out tall shapes only and that has a variant for wider shapes (game.tsv label "21:9",
     *  Profile.wideVariant): {variant, the window's w:h}, which that variant is laid out for (loader.c shape_apply); null otherwise */
    static String[] wideShape(Profile p, int widthPx, int heightPx, boolean landscapeLocked) {
        if (p.aspectVariant(ScreenShape.CHOICE) == null) return null;
        String wv = p.wideVariant(), shape = ScreenShape.wide(ScreenShape.ratio(widthPx, heightPx, landscapeLocked));
        return wv == null || shape == null ? null : new String[] {wv, shape};
    }

    /**
     * What suits a window of widthPx x heightPx: the native variant of the window's own shape when the pack has it (or will), else Screen shape when the game follows the window's
     * shape (the host's camera, or the pack's Screen shape variant), else the game as shipped. {@code state}: the pack's state of a variant by name (VariantState.of)
     */
    static Result of(Profile p, int widthPx, int heightPx, boolean landscapeLocked, Function<String, VariantState.State> state) {
        for (String v : p.variants.split(",")) {
            int eq = v.indexOf('=');
            if (eq <= 0) continue;
            String name = v.substring(0, eq), label = v.substring(eq + 1);
            if (!ScreenShape.near(widthPx, heightPx, landscapeLocked, label)) continue;
            VariantState.State s = state.apply(name);
            if (s == VariantState.State.READY) return new Result(Kind.NATIVE, label);
            if (s == VariantState.State.MISSING) return new Result(Kind.NATIVE_SOON, label);   // not Screen shape instead: the native mode is the one made for this shape
            // NONE: the game build has no such variant, so Screen shape is all there is
        }
        String shape = screenShape(p, widthPx, heightPx, landscapeLocked);
        String[] wide = shape == null ? wideShape(p, widthPx, heightPx, landscapeLocked) : null;
        if (wide != null) return new Result(state.apply(wide[0]) == VariantState.State.READY ? Kind.SCREEN : Kind.SHIPPED, null);   // as GameActivity.settingsEnv: the wide variant, when the pack has it
        if (shape == null) return new Result(Kind.SHIPPED, null);
        String sv = p.aspectVariant(ScreenShape.CHOICE);
        boolean follows = sv == null ? !p.cameraAspects.isEmpty() : state.apply(sv) == VariantState.State.READY || p.cameraFollows(shape);   // as GameActivity.settingsEnv: the variant, else the host's camera
        return new Result(follows ? Kind.SCREEN : Kind.SHIPPED, null);
    }
}
