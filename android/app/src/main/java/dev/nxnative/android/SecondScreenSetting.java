package dev.nxnative.android;

import android.app.Activity;
import android.content.Context;

import java.util.ArrayList;
import java.util.List;

/** Shared by While playing and Advanced search. Keep the existing global and per-game keys. */
final class SecondScreenSetting {
    static final String KEY = "DM_SECOND_SCREEN";

    private static String label(String value) {
        switch (SecondScreenPolicy.parse(value)) {
            case SecondScreenPolicy.AUTO: return Tx.s(R.string.game_auto);
            case SecondScreenPolicy.BUILT_IN: return Tx.s(R.string.second_screen_always);
            case SecondScreenPolicy.ANY: return Tx.s(R.string.second_screen_any);
            default: return Tx.s(R.string.game_off);
        }
    }

    private static String current(Context a, String id) {
        String own = AdvancedSettings.own(a, KEY, id);
        return id != null && own == null
                ? Tx.s(R.string.game_default_settings_value, label(AdvancedSettings.own(a, KEY, null))) : label(own);
    }

    static Ui.Setting row(Activity a, String id) {
        String title = Tx.s(R.string.second_screen);
        Ui.Setting row = new Ui.Setting(a, "📱", title, null).chevron(a)
                .value(current(a, id));
        row.view.setOnClickListener(v -> {
            List<String> names = new ArrayList<>();
            List<String> values = new ArrayList<>();
            if (id != null) {
                names.add(Tx.s(R.string.game_default_settings_value, label(AdvancedSettings.own(a, KEY, null))));
                values.add(null);
            }
            // Off for a game overrides global Auto or Always. Global Off restores the app default.
            for (String value : new String[] {"0", "3", "1"}) {
                names.add(label(value));
                values.add(id == null && value.equals("0") ? null : value);
            }
            String own = AdvancedSettings.own(a, KEY, id);
            int selected = values.indexOf(own);
            if (id == null && "0".equals(own)) selected = 0;
            Ui.choice(a, title, Tx.s(R.string.second_screen_note))
                    .setSingleChoiceItems(names.toArray(new String[0]), selected, (dialog, index) -> {
                        AdvancedSettings.set(a, KEY, id, values.get(index));
                        row.value(current(a, id));
                        dialog.dismiss();
                    }).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
        });
        return row;
    }
}
