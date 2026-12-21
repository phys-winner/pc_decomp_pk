package org.painkiller.port.launcher;

import android.app.Activity;
import android.app.AlertDialog;
import android.app.ProgressDialog;
import android.content.Context;
import android.content.Intent;
import android.os.Handler;
import android.widget.LinearLayout;
import android.widget.TextView;
import java.io.*;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.*;
import org.json.JSONObject;

/** Port-owned launcher page; uses the launcher's browser, work service and locked state. */
public final class Mods {
    private static final int ZIP=7311, FOLDER=7312;
    private static final String KEY="painkiller.mod";
    private static final String[][] TEXT={
        {"Mods","Моды","Mods","Mods","Mod","Mods","Mody","Mody"},
        {"Original game","Оригинальная игра","Originalspiel","Jeu original","Gioco originale","Juego original","Oryginalna gra","Původní hra"},
        {"Add a mod","Добавить мод","Mod hinzufügen","Ajouter un mod","Aggiungi mod","Añadir mod","Dodaj mod","Přidat mod"},
        {"Ready folder","Готовая папка","Entpackter Ordner","Dossier décompressé","Cartella estratta","Carpeta extraída","Rozpakowany folder","Rozbalená složka"},
        {"Remove","Удалить","Entfernen","Supprimer","Rimuovi","Eliminar","Usuń","Odstranit"},
        {"Mods use the original game engine and separate saves. Add a ZIP or unpacked folder; unpack RAR/7z with a file manager first.",
         "Моды работают на движке оригинальной игры и используют отдельные сохранения. Добавьте ZIP или готовую папку; RAR/7z сначала распакуйте файловым менеджером.",
         "Mods nutzen die Original-Engine und eigene Spielstände. ZIP oder entpackten Ordner hinzufügen; RAR/7z zuerst mit einem Dateimanager entpacken.",
         "Les mods utilisent le moteur original et leurs propres sauvegardes. Ajoutez un ZIP ou un dossier extrait ; décompressez RAR/7z avec un gestionnaire de fichiers.",
         "Le mod usano il motore originale e salvataggi separati. Aggiungi uno ZIP o una cartella estratta; estrai RAR/7z con un gestore file.",
         "Los mods usan el motor original y partidas separadas. Añade un ZIP o una carpeta extraída; descomprime RAR/7z con un gestor de archivos.",
         "Mody używają oryginalnego silnika i osobnych zapisów. Dodaj ZIP lub rozpakowany folder; RAR/7z rozpakuj menedżerem plików.",
         "Mody používají původní engine a vlastní uložené pozice. Přidejte ZIP nebo rozbalenou složku; RAR/7z nejprve rozbalte správcem souborů."},
        {"This mod includes replacement programs. They are not used; the game uses its original engine. Some mod features may not work.","Мод содержит заменённые программы. Они не используются: игра работает с оригинальным движком. Некоторые возможности мода могут не работать.",
         "Diese Mod enthält Ersatzprogramme. Sie werden nicht verwendet; das Spiel nutzt seine Original-Engine. Manche Mod-Funktionen funktionieren möglicherweise nicht.","Ce mod contient des programmes de remplacement. Ils ne sont pas utilisés ; le jeu utilise son moteur original. Certaines fonctions du mod peuvent ne pas fonctionner.",
         "La mod include programmi sostitutivi. Non vengono usati; il gioco usa il motore originale. Alcune funzioni della mod potrebbero non funzionare.","El mod incluye programas de reemplazo. No se usan; el juego usa su motor original. Algunas funciones del mod podrían no funcionar.",
         "Mod zawiera programy zastępcze. Nie są używane; gra korzysta z oryginalnego silnika. Niektóre funkcje moda mogą nie działać.","Mod obsahuje náhradní programy. Nepoužívají se; hra používá původní engine. Některé funkce modu nemusí fungovat."},
        {"Remove this mod?","Удалить этот мод?","Diese Mod entfernen?","Supprimer ce mod ?","Rimuovere questa mod?","¿Eliminar este mod?","Usunąć ten mod?","Odstranit tento mod?"},
        {"Also delete this mod's saves?","Удалить также сохранения этого мода?","Auch die Spielstände dieser Mod löschen?","Supprimer aussi les sauvegardes de ce mod ?","Eliminare anche i salvataggi della mod?","¿Eliminar también las partidas de este mod?","Usunąć też zapisy tego moda?","Smazat také uložené pozice modu?"},
        {"Keep saves","Сохранения оставить","Spielstände behalten","Garder les sauvegardes","Conserva salvataggi","Conservar partidas","Zachowaj zapisy","Ponechat uložené pozice"},
        {"Mod folder missing. Start the original game instead?","Папка мода не найдена. Запустить оригинальную игру?","Mod-Ordner fehlt. Originalspiel starten?","Dossier du mod introuvable. Lancer le jeu original ?","Cartella mod assente. Avviare il gioco originale?","Falta la carpeta del mod. ¿Iniciar el juego original?","Brak folderu moda. Uruchomić oryginalną grę?","Složka modu chybí. Spustit původní hru?"},
        {"Start original","Запустить оригинал","Original starten","Lancer l’original","Avvia originale","Iniciar original","Uruchom oryginał","Spustit původní hru"},
        {"Mod operation failed","Ошибка работы с модом","Mod-Vorgang fehlgeschlagen","Échec de l’opération du mod","Operazione mod fallita","Error al gestionar el mod","Operacja moda nie powiodła się","Operace modu selhala"},
        {"Exit the running game before changing mods.","Выйдите из запущенной игры перед сменой модов.","Beende das laufende Spiel, bevor du Mods wechselst.","Quittez le jeu en cours avant de changer de mod.","Esci dal gioco prima di cambiare mod.","Sal del juego antes de cambiar de mod.","Zamknij uruchomioną grę przed zmianą modów.","Před změnou modu ukončete spuštěnou hru."},
        {"Create new profile","Создать новый профиль","Neues Profil erstellen","Créer un profil","Crea nuovo profilo","Crear perfil nuevo","Utwórz nowy profil","Vytvořit nový profil"},
        {"Use kept saves","Использовать сохранённый профиль","Behaltene Spielstände nutzen","Utiliser les sauvegardes conservées","Usa i salvataggi conservati","Usar partidas conservadas","Użyj zachowanych zapisów","Použít ponechané pozice"},
        {"This archive or folder has no Painkiller mod content. Choose a mod ZIP or its unpacked Data folder.","В архиве или папке нет файлов мода Painkiller. Выберите ZIP мода или его распакованную папку Data.",
         "Dieses Archiv oder dieser Ordner enthält keine Painkiller-Mod. Wähle eine Mod-ZIP oder ihren entpackten Data-Ordner.","Cette archive ou ce dossier ne contient pas de mod Painkiller. Choisissez le ZIP du mod ou son dossier Data extrait.",
         "L'archivio o la cartella non contiene una mod Painkiller. Scegli lo ZIP della mod o la sua cartella Data estratta.","El archivo o la carpeta no contiene un mod de Painkiller. Elige el ZIP del mod o su carpeta Data extraída.",
         "Archiwum lub folder nie zawiera moda Painkiller. Wybierz ZIP moda lub rozpakowany folder Data.","Archiv nebo složka neobsahuje mod Painkiller. Vyberte ZIP modu nebo jeho rozbalenou složku Data."}
    };
    private static String t(Context c,int row) {
        String[] languages={"en","ru","de","fr","it","es","pl","cs"};
        String language=Texts.language(c);
        for (int i=0;i<languages.length;i++) if (language.equals(languages[i])) return TEXT[row][i];
        return TEXT[row][0];
    }
    public static File storage(Context c) { return Spec.get(c).storageRoot(); }
    private static File home(Context c) { return new File(storage(c),"mods"); }
    public static boolean validId(String id) { return id!=null && id.matches("[a-z0-9]{20}"); }
    public static File folder(Context c,String id) {
        return validId(id) ? new File(home(c),id) : null;
    }
    public static File userdata(Context c,String id) {
        // A sibling single segment fits the existing QA/userdata path rule (24 characters).
        return new File(storage(c),validId(id) ? "mod_"+id : "userdata");
    }
    private static String selected(Context c) { return State.get(c,State.CHOICES,KEY,""); }
    private static boolean available(Context c,String id) {
        File f=folder(c,id);
        return f!=null && f.isDirectory() && !Files.isSymbolicLink(f.toPath()) && new File(f,"mod.json").isFile();
    }
    private static JSONObject metadata(File folder) throws Exception {
        File file=new File(folder,"mod.json");
        if (file.length()>65536 || Files.isSymbolicLink(file.toPath())) throw new IOException("Invalid mod metadata");
        return new JSONObject(new String(Files.readAllBytes(file.toPath()),StandardCharsets.UTF_8));
    }
    private static final Map<String,JSONObject> cache=new java.util.concurrent.ConcurrentHashMap<>();
    private static String title(Context c,String id) {
        JSONObject record=cache.get(id);
        return record==null ? id : record.optString("title",id);
    }
    private static boolean warning(String id) {
        JSONObject record=cache.get(id);
        return record!=null && record.optBoolean("engineWarning",false);
    }
    public static void addAction(Activity activity,LinearLayout parent) {
        Ui ui=new Ui(activity);
        TextView button=ui.button("",Ui.SECONDARY,()->page(activity,null));
        button.setTag("painkiller.mods");
        button.setText(t(activity,0)+": "+(selected(activity).isEmpty() ? t(activity,1) : title(activity,selected(activity))));
        parent.addView(button);
        new Thread(()->{
            String id=selected(activity);
            if (validId(id)) try { cache.put(id,metadata(folder(activity,id))); } catch (Exception ignored) { }
            activity.runOnUiThread(()->{ if (!activity.isFinishing() && !activity.isDestroyed()) refresh(activity,button); });
        },"ModTitle").start();
        // No retained Activity references: page updates this button through its owning view tree.
        button.setOnClickListener(v->page(activity,button));
    }
    private static void refresh(Activity a,TextView button) {
        if (button==null) button=a.findViewById(android.R.id.content).findViewWithTag("painkiller.mods");
        if (button!=null) button.setText(t(a,0)+": "+(selected(a).isEmpty() ? t(a,1) : title(a,selected(a))));
    }
    private static void page(Activity a,TextView button) {
        if (Work.busy()) return;
        // Launch resumes an existing game process. Do not select or remove its live payload.
        for (Spec.Distribution d:Spec.get(a).distributions) if (Launch.running(a,d)) {
            message(a,t(a,13)); return;
        }
        new Thread(()->{
            try {
                int removed=ModImport.cleanupStaging(home(a),()->Work.busy());
                if (removed>0) android.util.Log.i("painkiller","mod staging cleanup: "+removed);
            } catch (IOException e) { android.util.Log.w("painkiller","mod staging cleanup",e); }
            List<String> ids=new ArrayList<>(), titles=new ArrayList<>(); ids.add(""); titles.add(t(a,1));
            File[] mods=home(a).listFiles();
            if (mods!=null) {
                Arrays.sort(mods,Comparator.comparing(File::getName));
                for (File f:mods) if (available(a,f.getName())) try {
                    JSONObject record=metadata(f); cache.put(f.getName(),record);
                    ids.add(f.getName()); titles.add(record.optString("title",f.getName()));
                } catch (Exception e) { android.util.Log.w("painkiller","mod metadata: "+f.getName(),e); }
            }
            a.runOnUiThread(()->{
                if (!a.isFinishing() && !a.isDestroyed() && !Work.busy()) showPage(a,button,ids,titles);
            });
        },"ModMetadata").start();
    }
    private static void showPage(Activity a,TextView button,List<String> ids,List<String> titles) {
        int checked=ids.indexOf(selected(a));
        AlertDialog dialog=new AlertDialog.Builder(a).setTitle(t(a,0)).setMessage(null)
            .setSingleChoiceItems(titles.toArray(new String[0]),checked,(d,which)->{
                String id=ids.get(which);
                if (!State.put(a,State.CHOICES,KEY,id)) { error(a,new IOException("Cannot save mod choice")); return; }
                refresh(a,button);
                if (warning(id)) message(a,t(a,6));
            }).setPositiveButton(android.R.string.ok,null)
            .setNeutralButton(t(a,2),(d,w)->add(a))
            .setNegativeButton(t(a,4),(d,w)->remove(a,button)).create();
        TextView note=new TextView(a); note.setPadding(24,16,24,16); note.setText(t(a,5));
        dialog.setView(note); dialog.show();
    }
    private static void add(Activity a) {
        if (Work.busy()) return;
        if (!Storage.allFiles(a)) { Storage.requestAllFiles(a,ZIP); return; }
        new AlertDialog.Builder(a).setTitle(t(a,2)).setItems(new String[]{"ZIP",t(a,3)},(d,which)-> {
            Intent picker=new Intent(a,FileBrowserActivity.class)
                .putExtra(FileBrowserActivity.MODE,which==0 ? Pickers.ZIP : Pickers.FOLDER)
                .putExtra(FileBrowserActivity.START,storage(a).getAbsolutePath());
            a.startActivityForResult(picker,which==0 ? ZIP : FOLDER);
        }).show();
    }
    public static boolean result(Activity a,int request,int result,Intent data) {
        if (request!=ZIP && request!=FOLDER) return false;
        if (result!=Activity.RESULT_OK) return true;
        String path=FileBrowserActivity.pickedPath(data);
        if (path==null) return true;
        new Thread(()->{
            try {
                List<String> kept=ModProfiles.find(storage(a),new File(path).getName());
                a.runOnUiThread(()->{
                    if (a.isFinishing() || a.isDestroyed() || Work.busy()) return;
                    if (kept.isEmpty()) install(a,path,null);
                    else {
                        List<String> choices=new ArrayList<>(); choices.add(t(a,14));
                        for (String id:kept) choices.add(t(a,15)+": "+id);
                        new AlertDialog.Builder(a).setTitle(t(a,2))
                            .setItems(choices.toArray(new String[0]),(d,w)->install(a,path,w==0 ? null : kept.get(w-1)))
                            .setNegativeButton(Texts.t(a,Texts.CANCEL),null).show();
                    }
                });
            } catch (Exception e) { a.runOnUiThread(()->error(a,e)); }
        },"ModProfiles").start();
        return true;
    }
    private static void install(Activity a,String path,String keptId) {
        String id=keptId!=null ? keptId : UUID.randomUUID().toString().replace("-", "").substring(0,20);
        Work.Job job=new Work.Job(t(a,2),folder(a,id)) {
            @Override void work() throws Exception {
                Work.Job owner=this;
                ModImport.install(new File(path),home(a),id,new ModImport.Progress() {
                    @Override public void check() throws IOException { owner.check(); }
                    @Override public void update(long done,long total,String file) {
                        owner.done=done; owner.total=total; owner.file=file;
                    }
                });
                cache.put(id,metadata(folder(a,id)));
            }
        };
        if (Work.start(a,job)) monitor(a,job,()->{
            page(a,null);
        },true);
    }
    private static void monitor(Activity a,Work.Job job,Runnable completed,boolean cancellable) {
        ProgressDialog dialog=new ProgressDialog(a); dialog.setTitle(job.title);
        dialog.setProgressStyle(ProgressDialog.STYLE_HORIZONTAL); dialog.setMax(1000);
        dialog.setCancelable(false); if (cancellable) dialog.setButton(ProgressDialog.BUTTON_NEGATIVE,Texts.t(a,Texts.CANCEL),(d,w)->job.cancel());
        dialog.show(); Handler handler=new Handler();
        handler.post(new Runnable() { @Override public void run() {
            if (a.isFinishing() || a.isDestroyed()) { dialog.dismiss(); return; }
            dialog.setProgress(job.permille()); dialog.setMessage(job.file);
            if (!job.finished) { handler.postDelayed(this,200); return; }
            dialog.dismiss();
            if (job.failure!=null && job.failure.code!=Failure.CANCELLED) error(a,job.failure);
            else if (job.failure==null) completed.run();
        }});
    }
    private static void remove(Activity a,TextView button) {
        String id=selected(a);
        if (!validId(id) || Work.busy()) return;
        new AlertDialog.Builder(a).setTitle(t(a,7)).setMessage(title(a,id))
            .setNegativeButton(Texts.t(a,Texts.CANCEL),null).setPositiveButton(t(a,4),(d,w)->{
                AlertDialog ask=new AlertDialog.Builder(a).setTitle(t(a,8))
                    .setNegativeButton(t(a,9),(d2,w2)->erase(a,id,false,button))
                    .setPositiveButton(t(a,4),(d2,w2)->erase(a,id,true,button)).create();
                ask.setOnShowListener(d2->ask.getButton(AlertDialog.BUTTON_NEGATIVE).requestFocus()); ask.show();
            }).show();
    }
    private static void erase(Activity a,String id,boolean saves,TextView button) {
        Work.Job job=new Work.Job(t(a,4),folder(a,id)) {
            @Override void work() throws Exception {
                if (!saves) {
                    JSONObject record=metadata(folder(a,id));
                    ModProfiles.keep(storage(a),id,record.optString("title",id),record.optString("source",id));
                }
                File retired=ModImport.retire(folder(a,id));
                cache.remove(id);
                if (selected(a).equals(id) && !State.put(a,State.CHOICES,KEY,"")) throw new IOException("Cannot save mod choice");
                ModImport.delete(retired);
                if (saves) ModImport.delete(userdata(a,id));
            }
        };
        if (Work.start(a,job)) monitor(a,job,()->{ refresh(a,button); page(a,button); },false);
    }
    public static String[] startOffer(Context c) {
        String id=selected(c);
        return id.isEmpty() || available(c,id) ? null : new String[]{t(c,0),t(c,10),t(c,11),Texts.t(c,Texts.CANCEL)};
    }
    public static boolean startAnswer(Context c,boolean accept) {
        return accept && State.put(c,State.CHOICES,KEY,"");
    }
    public static void prepare(Context c,Intent intent) {
        String id=selected(c);
        // GameActivity checks again: removing a folder after the offer must never silently start base.
        if (!id.isEmpty()) intent.putExtra("painkiller_mod",id);
        State.put(c,State.CHOICES,"painkiller.logProfile",validId(id) ? "mod_"+id : "userdata");
    }
    public static String logFile(Context c) {
        String profile=State.get(c,State.CHOICES,"painkiller.logProfile","userdata");
        if (!profile.matches("mod_[a-z0-9]{20}")) profile="userdata";
        return new File(new File(storage(c),profile),"painkiller.log").getPath();
    }
    public static String missingMessage(Context c) { return t(c,10); }
    private static void message(Activity a,String text) {
        new AlertDialog.Builder(a).setTitle(t(a,0)).setMessage(text).setPositiveButton(android.R.string.ok,null).show();
    }
    private static void error(Activity a,Exception e) {
        String detail=e instanceof Failure ? Texts.failure(a,(Failure)e) : e.getMessage();
        String cause=e instanceof Failure ? ((Failure)e).detail : e.getMessage();
        if ("No Data or game content found".equals(cause) || "No usable mod files".equals(cause)) detail=t(a,16);
        new AlertDialog.Builder(a).setTitle(t(a,12)).setMessage(detail).setPositiveButton(android.R.string.ok,null).show();
    }
}
