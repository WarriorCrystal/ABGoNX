import java.io.BufferedInputStream;
import java.io.FileInputStream;
import java.io.InputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;
import javax.crypto.Cipher;
import javax.crypto.CipherInputStream;
import javax.crypto.spec.IvParameterSpec;
import javax.crypto.spec.SecretKeySpec;

// Takes the game's downloadable content out of the repacked APK's assets/data.save.
//
// The game downloaded its content packs (karts, tracks, characters, music) from Rovio's servers after
// install; those servers are gone. The widely shared repack of v1.8.7 carries them in assets/data.save:
// a ZIP of an installed copy's data folder, encrypted by the repacker's save-restoring tool
// (com.savegame.SavesRestoringPortable) with the AES key below, which every copy of that repack contains.
//
// Only the content is extracted: files/data/**, files/avatarAssets/**, files/assets.xal_remote and
// files/cache_assets.xal. The archive's player save, preferences, caches and anything else are skipped.
//
// usage: java ExtractContent.java <data.save> <out dir>
//   writes <out dir>/data/data/com.rovio.angrybirdsgo/files/...
public class ExtractContent {
    static final byte[] IV = {63, -58, -11, -126, 26, 62, 2, -60, 55, 87, 102, -89, -106, -81, -31, -8};
    static final byte[] KEY = {-127, -12, -15, -82, -48, 80, -107, -126, -100, -47, -48, -18, -32, 71, -82, -90};

    static boolean wanted(String n) {
        return n.startsWith("files/data/") || n.startsWith("files/avatarAssets/")
            || n.equals("files/assets.xal_remote") || n.equals("files/cache_assets.xal");
    }

    public static void main(String[] args) throws Exception {
        if (args.length != 2) { System.err.println("usage: java ExtractContent.java <data.save> <out dir>"); System.exit(2); }
        Path out = Path.of(args[1], "data", "data", "com.rovio.angrybirdsgo").toAbsolutePath().normalize();
        Cipher cipher = Cipher.getInstance("AES/CBC/PKCS5Padding");
        cipher.init(Cipher.DECRYPT_MODE, new SecretKeySpec(KEY, "AES"), new IvParameterSpec(IV));
        int files = 0; long bytes = 0;
        try (InputStream in = new CipherInputStream(new BufferedInputStream(new FileInputStream(args[0]), 1 << 20), cipher);
             ZipInputStream zip = new ZipInputStream(in)) {
            for (ZipEntry e; (e = zip.getNextEntry()) != null; ) {
                String n = e.getName().replace('\\', '/');
                if (e.isDirectory() || !wanted(n)) continue;
                Path dst = out.resolve(n).normalize();
                if (!dst.startsWith(out)) throw new IllegalStateException("bad entry name: " + n);
                Files.createDirectories(dst.getParent());
                bytes += Files.copy(zip, dst, StandardCopyOption.REPLACE_EXISTING);
                files++;
            }
        } catch (java.io.IOException ex) {
            if (files == 0) {
                System.err.println("data.save could not be read as the repack's content archive: " + ex.getMessage());
                System.exit(1);
            }
            throw ex;
        }
        if (files == 0) { System.err.println("no game content found in data.save"); System.exit(1); }
        System.out.printf("content: %d files, %d MB%n", files, bytes >> 20);
    }
}
