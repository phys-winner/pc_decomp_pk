package org.painkiller.port;

import android.graphics.Typeface;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewGroup;
import android.widget.AdapterView;
import android.widget.ArrayAdapter;
import android.widget.CheckBox;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.SeekBar;
import android.widget.Spinner;
import android.widget.TextView;

/** Tools over GameControls' editable preview (the UT3 port's editor). Edits stay in memory until Save. */
final class TouchLayoutEditor extends LinearLayout {
    private final GameControls controls;
    private final GameActivity activity;
    private final LinearLayout arrangement;
    private final Spinner selection;
    private final SeekBar size;
    private final CheckBox visible;
    private final TextView caption;
    private final TextView reset, opacityPage;
    private ScrollView opacityList;
    private boolean resetArmed;
    private final int[] ids = TouchLayout.ORDER;
    private boolean updating;

    TouchLayoutEditor(GameActivity context, GameControls controls) {
        super(context);
        this.controls = controls;
        this.activity = context;
        setOrientation(VERTICAL);
        setPadding(dp(12), dp(6), dp(12), dp(6));
        setBackgroundColor(0xED141820);
        arrangement = new LinearLayout(context);
        arrangement.setOrientation(VERTICAL);
        addView(arrangement);
        caption = new TextView(context);
        caption.setTextColor(0xFFFFFFFF);
        caption.setTextSize(12);
        arrangement.addView(caption);
        selection = new Spinner(context);
        String[] names = new String[ids.length];
        for (int i = 0; i < ids.length; i++) names[i] = controls.label(ids[i]);
        ArrayAdapter<String> adapter = new ArrayAdapter<String>(context, android.R.layout.simple_spinner_item, names) {
            @Override public View getView(int position, View recycled, ViewGroup parent) {
                TextView row = (TextView) super.getView(position, recycled, parent);
                row.setTextColor(0xFFFFFFFF); row.setBackgroundColor(0xFF252C38); return row;
            }
            @Override public View getDropDownView(int position, View recycled, ViewGroup parent) {
                TextView row = (TextView) super.getDropDownView(position, recycled, parent);
                row.setTextColor(0xFFFFFFFF); row.setBackgroundColor(0xFF252C38); return row;
            }
        };
        adapter.setDropDownViewResource(android.R.layout.simple_spinner_dropdown_item);
        selection.setAdapter(adapter);
        arrangement.addView(selection, new LayoutParams(-1, dp(44)));
        selection.setOnItemSelectedListener(new AdapterView.OnItemSelectedListener() {
            @Override public void onItemSelected(AdapterView<?> parent, View view, int index, long id) {
                if (!updating) { controls.editSelect(ids[index]); refresh(); }
            }
            @Override public void onNothingSelected(AdapterView<?> parent) { }
        });
        size = new SeekBar(context);
        size.setMax(156);
        arrangement.addView(size, new LayoutParams(-1, dp(40)));
        size.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(SeekBar bar, int value, boolean user) {
                if (user && !updating) { controls.editSize(value + 44); refresh(); }
            }
            @Override public void onStartTrackingTouch(SeekBar bar) { }
            @Override public void onStopTrackingTouch(SeekBar bar) { }
        });
        visible = new CheckBox(context);
        visible.setText(activity.say("Show control", "Отображать элемент",
            "Element anzeigen", "Afficher la commande", "Mostra il comando",
            "Mostrar control", "Zobrazit prvek", "Pokaż element"));
        visible.setTextColor(0xFFFFFFFF);
        arrangement.addView(visible, new LayoutParams(-1, dp(40)));
        visible.setOnCheckedChangeListener((button, checked) -> { if (!updating) controls.editHidden(!checked); });
        LinearLayout pages = new LinearLayout(context);
        addView(pages);
        opacityPage = button(pages, activity.say("Button opacity", "Прозрачность кнопок",
            "Tastendeckkraft", "Opacité des boutons", "Opacità dei pulsanti",
            "Opacidad de botones", "Krytí tlačítek", "Krycie przycisków"), this::toggleOpacityPage);
        LinearLayout actions = new LinearLayout(context);
        actions.setGravity(Gravity.CENTER);
        addView(actions);
        // A second tap confirms the reset: no Android dialog over the game.
        reset = button(actions, activity.say("Reset", "Сброс",
            "Zurücksetzen", "Réinitialiser", "Ripristina",
            "Restablecer", "Obnovit", "Zresetuj"), this::resetLayout);
        button(actions, activity.say("Cancel", "Отмена",
            "Abbrechen", "Annuler", "Annulla",
            "Cancelar", "Zrušit", "Anuluj"), () -> controls.endLayoutEditor(false));
        button(actions, activity.say("Save", "Сохранить",
            "Speichern", "Enregistrer", "Salva",
            "Guardar", "Uložit", "Zapisz"), () -> controls.endLayoutEditor(true));
        caption.setOnTouchListener(new View.OnTouchListener() {
            float x, y, tx, ty;
            @Override public boolean onTouch(View view, MotionEvent event) {
                if (event.getActionMasked() == MotionEvent.ACTION_DOWN) {
                    x = event.getRawX(); y = event.getRawY(); tx = getTranslationX(); ty = getTranslationY(); return true;
                }
                if (event.getActionMasked() == MotionEvent.ACTION_MOVE) {
                    View parent = (View) getParent();
                    if (parent != null) {
                        setTranslationX(Math.max(-getLeft(), Math.min(parent.getWidth() - getRight(), tx + event.getRawX() - x)));
                        setTranslationY(Math.max(-getTop(), Math.min(parent.getHeight() - getBottom(), ty + event.getRawY() - y)));
                    }
                    return true;
                }
                return true;
            }
        });
        post(this::refresh);
    }

    private int dp(int value) { return Math.round(value * getResources().getDisplayMetrics().density); }

    private void resetLayout() {
        if (!resetArmed) {
            resetArmed = true;
            reset.setText(activity.say("Confirm reset?", "Точно сбросить?",
                "Wirklich zurücksetzen?", "Confirmer la réinitialisation ?", "Confermi il ripristino?",
                "¿Restablecer?", "Opravdu obnovit?", "Potwierdzić reset?"));
            return;
        }
        resetArmed = false;
        reset.setText(activity.say("Reset", "Сброс",
            "Zurücksetzen", "Réinitialiser", "Ripristina",
            "Restablecer", "Obnovit", "Zresetuj"));
        controls.resetEditedLayout();
        refresh();
    }

    @Override protected void onMeasure(int widthSpec, int heightSpec) {
        if (opacityList != null && MeasureSpec.getMode(heightSpec) == MeasureSpec.AT_MOST) {
            // Keep the navigation and save controls outside the scrolling area.
            int height = Math.round(MeasureSpec.getSize(heightSpec) * .85f);
            heightSpec = MeasureSpec.makeMeasureSpec(height, MeasureSpec.EXACTLY);
        }
        super.onMeasure(widthSpec, heightSpec);
    }

    private void toggleOpacityPage() {
        if (opacityList != null) {
            removeView(opacityList);
            opacityList = null;
            arrangement.setVisibility(VISIBLE);
            reset.setVisibility(VISIBLE);
            opacityPage.setText(activity.say("Button opacity", "Прозрачность кнопок",
                "Tastendeckkraft", "Opacité des boutons", "Opacità dei pulsanti",
                "Opacidad de botones", "Krytí tlačítek", "Krycie przycisków"));
            return;
        }
        setTranslationX(0);
        setTranslationY(0);
        arrangement.setVisibility(GONE);
        reset.setVisibility(GONE);
        resetArmed = false;
        reset.setText(activity.say("Reset", "Сброс",
            "Zurücksetzen", "Réinitialiser", "Ripristina",
            "Restablecer", "Obnovit", "Zresetuj"));
        opacityPage.setText(activity.say("Back to arrangement", "К расстановке кнопок",
            "Zurück zur Anordnung", "Retour au placement", "Torna alla disposizione",
            "Volver a la disposición", "Zpět k rozmístění", "Wróć do rozmieszczania"));
        opacityList = new ScrollView(getContext());
        LinearLayout rows = new LinearLayout(getContext());
        rows.setOrientation(VERTICAL);
        opacityList.addView(rows);
        addView(opacityList, 1, new LayoutParams(-1, 0, 1));
        addOpacityLabel(rows, activity.say(
            "100% follows Button look. At 0%, controls still respond.",
            "100% соответствует настройке «Яркость кнопок». При 0% кнопки остаются активными.",
            "100% übernimmt die Tastendeckkraft. Auch bei 0% bleiben die Elemente bedienbar.", "À 100%, l’opacité suit le réglage général. À 0%, les commandes restent actives.", "Al 100% si usa l’opacità generale. Allo 0% i comandi restano attivi.",
            "Al 100% se usa la opacidad general. Al 0% los controles siguen respondiendo.", "Při 100% platí celkové krytí. Při 0% prvky stále reagují.", "Przy 100% obowiązuje ogólne krycie. Przy 0% elementy nadal reagują."));
        for (int control : ids) {
            switch (control) {
            case TouchLayout.FIRE: addOpacityGroup(rows, activity.say("Main controls", "Основные элементы",
                "Hauptsteuerung", "Commandes principales", "Comandi principali",
                "Controles principales", "Hlavní ovládání", "Główne sterowanie")); break;
            case TouchLayout.WEAPON1: addOpacityGroup(rows, activity.say("Weapon slots", "Слоты оружия",
                "Waffenplätze", "Emplacements d’armes", "Slot armi",
                "Ranuras de armas", "Pozice zbraní", "Pola broni")); break;
            case TouchLayout.ROCKET_JUMP: addOpacityGroup(rows, activity.say("Extra actions", "Дополнительные действия",
                "Zusatzaktionen", "Actions supplémentaires", "Azioni extra",
                "Acciones adicionales", "Další akce", "Dodatkowe akcje")); break;
            case TouchLayout.MOVE_FORWARD: addOpacityGroup(rows, activity.say("Directional buttons", "Кнопки движения",
                "Richtungstasten", "Boutons directionnels", "Pulsanti direzionali",
                "Botones de dirección", "Směrová tlačítka", "Przyciski kierunkowe")); break;
            default: break;
            }
            String name = controls.label(control);
            TextView label = addOpacityLabel(rows, name + " · " + controls.editOpacity(control) + "%");
            SeekBar slider = new SeekBar(getContext());
            slider.setMax(100);
            slider.setProgress(controls.editOpacity(control));
            slider.setContentDescription(name);
            rows.addView(slider, new LayoutParams(-1, dp(44)));
            slider.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
                @Override public void onProgressChanged(SeekBar bar, int value, boolean user) {
                    if (!user) return;
                    controls.editOpacity(control, value);
                    label.setText(name + " · " + value + "%");
                }
                @Override public void onStartTrackingTouch(SeekBar bar) { }
                @Override public void onStopTrackingTouch(SeekBar bar) { }
            });
        }
    }

    private TextView addOpacityLabel(LinearLayout rows, String text) {
        TextView label = new TextView(getContext());
        label.setText(text);
        label.setTextColor(0xFFFFFFFF);
        rows.addView(label);
        return label;
    }

    private void addOpacityGroup(LinearLayout rows, String text) {
        TextView heading = addOpacityLabel(rows, text);
        heading.setPadding(0, dp(12), 0, dp(4));
        heading.setTypeface(null, Typeface.BOLD);
    }

    private TextView button(LinearLayout row, String text, Runnable action) {
        TextView button = new TextView(getContext());
        button.setText(text);
        button.setTextSize(11);
        button.setTextColor(0xFFFFFFFF);
        button.setGravity(Gravity.CENTER);
        button.setBackgroundColor(0xFF344355);
        button.setFocusable(true);
        button.setAccessibilityDelegate(new View.AccessibilityDelegate() {
            @Override public void onInitializeAccessibilityNodeInfo(View view, android.view.accessibility.AccessibilityNodeInfo info) {
                super.onInitializeAccessibilityNodeInfo(view, info);
                info.setClassName("android.widget.Button");
            }
        });
        LayoutParams params = new LayoutParams(0, dp(44), 1);
        params.setMargins(dp(3), 0, dp(3), 0);
        row.addView(button, params);
        button.setOnClickListener(v -> action.run());
        return button;
    }

    void refresh() {
        updating = true;
        for (int i = 0; i < ids.length; i++) if (ids[i] == controls.editSelection()) selection.setSelection(i);
        int diameter = Math.round(controls.editSize());
        size.setProgress(Math.max(0, diameter - 44));
        visible.setChecked(!controls.editHidden());
        caption.setText(activity.say("Drag buttons to move them. Pinch to resize. Drag this header to move the panel. Size: ",
            "Кнопки — перетаскивать, размер — двумя пальцами. Панель — за заголовок. Размер: ",
            "Ziehe Tasten zum Verschieben. Ändere die Größe mit zwei Fingern. Ziehe diese Kopfzeile, um das Feld zu verschieben. Größe: ", "Glissez les boutons pour les déplacer. Pincez pour les redimensionner. Glissez cet en-tête pour déplacer le panneau. Taille : ", "Trascina i pulsanti per spostarli. Usa due dita per ridimensionarli. Trascina questa intestazione per spostare il pannello. Dimensione: ",
            "Arrastra los botones para moverlos y usa dos dedos para cambiar el tamaño. Arrastra este encabezado para mover el panel. Tamaño: ", "Tlačítka přesunete tažením, velikost změníte dvěma prsty. Tažením tohoto záhlaví přesunete panel. Velikost: ", "Przeciągnij przyciski, aby je przesunąć. Zmień rozmiar dwoma palcami. Przeciągnij ten nagłówek, aby przesunąć panel. Rozmiar: ") + diameter + " dp");
        updating = false;
    }
}
