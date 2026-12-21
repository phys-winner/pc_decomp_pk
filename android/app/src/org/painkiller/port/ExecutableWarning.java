package org.painkiller.port;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.widget.*;
import java.io.*;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.*;
import org.json.JSONObject;

/** Android storage/UI adapter; called from the common GameActivity start gate. */
final class ExecutableWarning {
    static final String HIDDEN="unsupportedExecutablesHidden";
    static final String ACCEPTED="unsupportedExecutablesAcceptedV1";
    static ExecutableCheck.Result inspect(Context context,File game,File mod,String mount,String fd,String sidecar) {
        long start=android.os.SystemClock.elapsedRealtime();
        ExecutableCheck.Cache cache=new ExecutableCheck.Cache(new File(context.getFilesDir(),"exe-check.cache"));
        ExecutableCheck.Result result;
        Set<String> accepted=new HashSet<>(context.getSharedPreferences("port",Context.MODE_PRIVATE)
            .getStringSet(ACCEPTED,Collections.emptySet())); // the legacy global flag is not an acceptance
        Map<String,String> imported=null; String title=mod==null ? null : mod.getName();
        if (mod!=null) try {
            File metadata=new File(mod,"mod.json");
            if (metadata.length()>65536 || Files.isSymbolicLink(metadata.toPath())) throw new IOException("Invalid mod metadata");
            JSONObject json=new JSONObject(new String(Files.readAllBytes(metadata.toPath()),StandardCharsets.UTF_8));
            title=json.optString("title",title);
            JSONObject records=json.optJSONObject("executables");
            if (records!=null) {
                imported=new HashMap<>();
                for (String name:ExecutableCheck.NAMES) {
                    String hash=records.optString(name,"");
                    if (hash.matches("[0-9a-f]{64}")) imported.put(name,hash);
                }
            }
        } catch (Exception e) { android.util.Log.w("painkiller","exe metadata: "+e); }
        try {
            if (mount!=null && !mount.isEmpty()) {
                if (fd==null || !fd.matches("[0-9]+") || sidecar==null) throw new IOException("Missing executable mount descriptor");
                result=ExecutableCheck.checkMounted(new File(mount),new File("/proc/self/fd/"+fd),new File(sidecar),
                    mod,title,imported,cache,false);
            } else result=ExecutableCheck.check(game,mod,title,imported,cache,false);
        } catch (IOException | RuntimeException e) {
            result=new ExecutableCheck.Result(); result.unreadable++; result.baseUnreadable++;
            android.util.Log.w("painkiller","exe inspection: "+e);
        }
        result.accept(accepted);
        for (String error:result.errors) android.util.Log.w("painkiller","[port] exe check unreadable: "+error);
        try { cache.save(); } catch (IOException e) { android.util.Log.w("painkiller","exe cache: "+e); }
        StringBuilder names=new StringBuilder();
        for (ExecutableCheck.Finding f:result.unsupported) {
            if (names.length()>0) names.append(", ");
            names.append(f.mod==null ? "base" : "mod").append('/').append(f.name);
        }
        android.util.Log.i("painkiller","[port] exe check: "+result.verdict()+"; "+names
            +"; missing="+result.missing+"; unreadable="+result.unreadable
            +"; cache="+cache.hits+" read="+cache.reads+"; "+(android.os.SystemClock.elapsedRealtime()-start)+" ms");
        return result;
    }
    static AlertDialog show(Activity activity,ExecutableCheck.Result result,String language,Runnable accepted) {
        boolean ru="ru".equals(language);
        int pad=(int)(20*activity.getResources().getDisplayMetrics().density+0.5f);
        LinearLayout body=new LinearLayout(activity); body.setOrientation(LinearLayout.VERTICAL);
        body.setPadding(pad,0,pad,0);
        StringBuilder text=new StringBuilder(ru ? "Обнаружены неподдерживаемые исполняемые файлы:" : "Unsupported executable files were found:");
        final List<ExecutableCheck.Finding> shown=result.pending();
        Set<String> displayed=new HashSet<>();
        for (ExecutableCheck.Finding f:shown) {
            if (!displayed.add(f.scope+"|"+f.name)) continue;
            text.append('\n').append(f.mod==null ? (ru ? "Основная игра" : "Base game")
                : (ru ? "Мод \"" : "Mod \"")+f.mod+"\"").append(": Bin/").append(f.name);
        }
        text.append(ru ? "\n\nРабота игры не гарантируется. Нажмите OK, чтобы продолжить."
            : "\n\nOperation is not guaranteed. Press OK to continue.");
        TextView message=new TextView(activity); message.setText(text); message.setTextSize(16);
        final int height=Math.min((int)(180*activity.getResources().getDisplayMetrics().density),
            activity.getResources().getDisplayMetrics().heightPixels*45/100);
        ScrollView scroll=new ScrollView(activity) {
            @Override protected void onMeasure(int width,int ignoredHeight) {
                super.onMeasure(width,android.view.View.MeasureSpec.makeMeasureSpec(height,android.view.View.MeasureSpec.AT_MOST));
            }
        };
        scroll.addView(message);
        body.addView(scroll,new LinearLayout.LayoutParams(-1,-2));
        CheckBox hide=new CheckBox(activity);
        hide.setText(ru ? "Больше не показывать этот диалог" : "Do not show this dialog again");
        body.addView(hide,new LinearLayout.LayoutParams(-1,-2));
        // Bound the text area in landscape, keeping the checkbox and OK reachable.
        AlertDialog dialog=new AlertDialog.Builder(activity)
            .setTitle(ru ? "Неподдерживаемые файлы" : "Unsupported executables")
            .setView(body).setCancelable(false).setPositiveButton("OK",(d,which)-> {
                // This activity and all direct starts run in the game process; commit survives force-stop.
                if (hide.isChecked()) {
                    android.content.SharedPreferences prefs=activity.getSharedPreferences("port",Context.MODE_PRIVATE);
                    Set<String> keys=new HashSet<>(prefs.getStringSet(ACCEPTED,Collections.emptySet()));
                    for (ExecutableCheck.Finding finding:shown) keys.add(finding.key());
                    prefs.edit().putStringSet(ACCEPTED,keys).commit();
                }
                accepted.run();
            }).create();
        dialog.show();
        return dialog;
    }
    static AlertDialog refusal(Activity activity,List<String> files,boolean layout,String language,Runnable back) {
        boolean ru="ru".equals(language);
        StringBuilder text=new StringBuilder(layout
            ? (ru ? "Эти файлы нельзя использовать с этим портом: их структура или необходимые порту данные отличаются от эталонных."
                  : "These files cannot be used with this port: their layout or required reference content differs.")
            : (ru ? "Не удалось подготовить исполняемые файлы. Игра не запущена. Проверьте файлы игры и свободное место."
                  : "Could not prepare executable files. The game has not started. Check the game files and free space."));
        for (String file:files) text.append("\n\n").append(ru ? "Основная игра: Bin/" : "Base game: Bin/").append(file);
        if (layout) text.append(ru ? "\n\nВосстановите эталонные файлы игры." : "\n\nRestore the reference game files.");
        AlertDialog dialog=new AlertDialog.Builder(activity)
            .setTitle(ru ? "Запуск невозможен" : "Cannot start the game")
            .setMessage(text).setCancelable(false)
            .setPositiveButton(ru ? "Вернуться в лаунчер" : "Back to launcher",(d,which)->back.run()).create();
        dialog.show(); return dialog;
    }
}
