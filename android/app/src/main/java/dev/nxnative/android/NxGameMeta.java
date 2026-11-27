package dev.nxnative.android;

import java.io.IOException;

/** A card's metadata for one edition of an NX archive. */
final class NxGameMeta {
    private NxGameMeta() {}

    static Nup.Meta read(Nup archive, int program, String language) throws IOException {
        Nup.Meta meta = archive.gameMeta(program);
        if (meta.icon != null && meta.title != null && meta.publisher != null && meta.version != null && program == 0) return meta;
        String spec = DumpLayout.nxControl(archive, program);
        Nacp.Control control = spec == null ? null : Nacp.read(spec, language, meta.icon == null);
        if (control == null) return meta;
        if (meta.icon == null) meta.icon = control.icon;
        if (meta.title == null) meta.title = control.title;
        if (meta.publisher == null || program != 0 && control.publisher != null) meta.publisher = control.publisher;
        if (meta.version == null || program != 0 && control.version != null) meta.version = control.version;
        return meta;
    }
}
