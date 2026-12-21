package org.painkiller.port;

import java.io.*;
import java.util.*;

/** Generated reference constants: tests/pe_layout_reference.py --write; source hashes are pinned. */
final class ExecutableLayout {
    static final class Spec {
        final String name, sourceHash, layoutHash;
        final int size;
        final int[][] mutable;
        Spec(String name,int size,String sourceHash,String layoutHash,String ranges) {
            this.name=name; this.size=size; this.sourceHash=sourceHash; this.layoutHash=layoutHash;
            String[] parts=ranges.split(";"); mutable=new int[parts.length][2];
            for (int i=0;i<parts.length;i++) {
                String[] pair=parts[i].split(":");
                mutable[i][0]=Integer.parseInt(pair[0],16); mutable[i][1]=Integer.parseInt(pair[1],16);
            }
        }
    }
    static final Spec[] SPECS={
        new Spec("Engine.dll", 4440064, "100aea0ae0f22e4e9ec745d0f4c6ea6d02061ebe296ee2e7b4eab84b67f93c52", "e7c50cb0d13407de8e65d80339e2ff27b532e247f28bfda29312931bd6a31bde",
            "3e6000:4;3e6118:8;3e6138:8;3e6144:4;3e6150:8;3e615c:4;3e616c:15;3e6189:d;3e6208:8;3e6220:4c;3e6270:84;3e62f8:84;3e6380:84;3e6408:cd;3e64d9:2b;3e651e:43;3e656c:4;3e657c:4d;3e65d0:118;3e66ec:4;3e6768:388;3e6af8:4;3e6b00:18;3e6b1c:10;3e6b34:16;3e6b4e:2;3e6b54:17;3e6b6f:5;3e6b78:10;3e6b8c:2b;3e6bbb:26;3e6be9:af;3e6c9c:9;3e6ca9:26;3e6cd3:1c;3e6cf3:2b;3e6d22:18;3e6d3e:5c;3e6d9e:49;3e6df0:4d;3e6e41:5e;3e6ea3:15;3e6ebc:23;3e6ee3:26;3e6f0d:49;3e6f5a:32;3e6fc4:c;3e6fd4:5;3e6fdd:3;3e6ff0:14;3e7008:4;3e7010:c;3e7020:4;3e702c:4;3e7038:4;3e7040:8;3e7070:4;3e7078:80;3e70fc:1;3e7104:54;3e7160:c;3e7174:10;3e7188:1;3e718d:14;3e71a5:23;3e71cc:8c;3e725c:4;3e7268:4;3e7278:4;3e7280:80;3e7304:17;3e731f:1;3e7324:14;3e733c:8;3e7350:20;3e73b0:40;3e73f8:18;3e7414:4;3e741c:a;3e742a:266;3e7694:4;3e7744:a;3e7752:2c;3e7782:84;3e780a:86;3e7894:4;3e78d8:18;3e78f8:10;3e790c:1c;3e792c:4;3e7954:4;3e795c:4;3e7968:71;3e79dd:21;3e7afe:6;3e7b09:22;3e7b2f:30;3e7b63:1;3e7b74:99;3e7cc0:c;3e7cdc:1d;3e7cfd:50;3e7d51:4;3e7d61:15;3e7d7a:4;3e7d82:4;3e7d8d:1;3e7d92:4;3e7d9a:8f;3e7e2d:10;3e7e41:17;3e7e5c:3c;3e7e9c:3c;3e7ee0:21;3e7f05:30;3e7f39:2a;3e7f67:6;3e7f71:3;3e7f78:4;3e7f80:4;3e7f88:4;3e7f90:4;3e7f99:3;3e7fa1:3;3e7fa8:4;3e7fb0:4;3e7fb8:4;3e7fc1:3;3e7fc8:4;3e7fd0:1;3e7fd9:3;3e7fe0:4;3e7fe8:4;3e7ff0:4;3e7ff8:4;3e8000:4;3e8009:3;3e8011:3;3e8018:4;3e8020:4;3e8028:4;3e8030:4;3e8038:4;3e8040:4;3e8048:4;3e8050:4;3e8058:5;3e8063:19;3e8080:4;3e8088:4;3e8090:4;3e8099:3;3e80a1:3;3e80a9:3;3e80b1:3;3e80b8:4;3e80c1:3;3e80c8:4;3e80d0:4;3e80d8:4;3e80e0:4;3e80e8:4;3e80f0:4;3e80f8:1;3e8100:4;3e8108:4;3e8110:e;3e8122:12e;3e8278:8;3e8284:15;3e829d:8;3e82a9:8;3e82b5:8;3e82c1:8;3e82cd:6;3e82d9:8;3e82e5:8;3e82f1:8;3e82fd:32;3e8333:3f;3e8376:1;3e837b:92;3e8411:36;3e844b:15;3e8464:21;3e8489:7b;3e8508:3;3e850f:2d;3e8540:ac0;3e9008:ff8"),
        new Spec("Painkiller.exe", 1474560, "04847e193c96120edf55e4735c29c52401918ae6c327443788e9667d86d7da97", "46dc98e6fbd5de1d315afda5113ccf41319030d2298433c91de5d9f7952065fb",
            "8d000:4;8d118:8;8d134:8;8d140:8;8d14c:2;8d158:5;8d161:1b;8d180:e;8d192:2;8d198:11;8d1ad:3;8d1b4:14;8d1d0:c;8d1e0:e;8d1f2:2;8d1f8:11;8d20d:3;8d214:14;8d230:17;8d24b:1;8d250:17;8d26b:1;8d270:1d;8d291:3;8d298:1b;8d2b7:1;8d2bc:17;8d2d7:1;8d2dc:17;8d2f7:1;8d2fc:1d;8d31d:3;8d324:1b;8d343:1;8d348:18;8d368:14;8d384:11;8d399:3;8d3a0:11;8d3b5:3;8d3bc:b;8d3cb:1;8d3d0:10;8d3e8:13;8d3ff:1;8d404:13;8d41b:1;8d420:15;8d439:3;8d440:18;8d460:17;8d47b:1;8d480:1e;8d4a2:2;8d4a8:1d;8d4c9:3;8d4d0:50;8d570:17;8d58b:1;8d590:1d;8d5b1:3;8d5b8:1a;8d5d6:2;8d5dc:d;8d5ed:3;8d5f4:11;8d609:3;8d610:15;8d629:3;8d630:17;8d64b:1;8d650:f;8d663:1;8d668:10;8d680:12;8d696:2;8d69c:39;8d6d9:3;8d6e0:11;8d6f5:3;8d6fc:1d;8d71d:3;8d724:3a;8d762:2;8d768:1b;8d787:1;8d78c:2e;8d7be:6;8d7c8:4;8d7d0:4;8d7d8:c;8d7e9:b;8d7f8:1;8d800:4;8d808:4;8d810:4;8d818:4;8d822:a;8d844:8;8d850:e;8d862:2;8d868:11;8d87d:3;8d884:e;8d896:2;8d89c:c;8d8ac:1c;8d8cc:19;8d8e9:3;8d8f0:19;8d90d:3;8d914:15;8d92d:3;8d934:a;8d942:2;8d948:10;8d960:10;8d978:f;8d98b:1;8d990:d;8d9a1:3;8d9a8:b;8d9b7:1;8d9bc:18;8d9dc:b;8d9eb:1;8d9f0:e;8da02:2;8da08:f;8da1b:1;8da20:10;8da38:10;8da50:12;8da66:2;8da6c:f;8da7f:1;8da84:11;8da99:3;8daa0:14;8dabc:12;8dad2:2;8dad8:10;8daf0:c;8db04:11;8db19:3;8db21:7;8db30:4;8db3c:12;8db52:2;8db58:12;8db6e:2;8db74:18;8db94:11;8dba9:3;8dbb0:c;8dbc4:1c;8dbe8:13;8dbff:1;8dc04:f;8dc17:9;8dc24:12;8dc3a:2;8dc40:f;8dc53:1;8dc58:14;8dc74:18;8dc95:7;8dca4:4;8dcb0:11;8dcc5:3;8dccc:16;8dce6:2;8dcec:13;8dd03:1;8dd08:10;8dd20:13;8dd37:1;8dd3c:10;8dd54:17;8dd6f:1;8dd74:19;8dd91:3;8dd98:16;8ddb2:2;8ddb8:17;8ddd3:1;8ddd8:17;8ddf3:69;8de61:7;8de70:4;8de7c:8;8de8c:4;8de94:1c;8deb4:8;8dec4:4;8ded0:8;8dee0:4;8dee8:8;8def4:8;8df04:4;8df10:8;8df20:4;8df2c:8;8df3c:4;8df48:14;8df68:8;8df78:4;8df84:8;8df94:4;8dfa0:8;8dfb0:4;8dfbc:8;8dfcc:4;8dfd8:8;8dfe8:4;8dff4:8;8e004:4;8e010:8;8e020:4;8e028:8;8e034:5;8e044:4;8e050:8;8e060:4;8e06c:8;8e07c:4;8e088:8;8e098:4;8e0a4:8;8e0b4:4;8e0bc:1c;8e0e8:10;8e0fc:4;8e108:129;8e235:50;8e289:4;8e299:15;8e2b2:4;8e2ba:4;8e2c5:1;8e2ca:4;8e2d2:8f;8e365:10;8e379:5;8e382:3e;8e3c4:c;8e3d8:4;8e3e0:26;8e40a:84;8e492:a2;8e53c:4;8e558:120;8e67c:4;8e684:a;8e692:266;8e901:13;8e918:4;8e920:4;8e928:4;8e939:3;8e941:3;8e949:3;8e951:3;8e959:3;8e960:4;8e968:4;8e970:4;8e978:4;8e980:4;8e988:4;8e990:4;8e998:4;8e9a0:4;8e9a8:d0;8ea7c:3c;8eabc:3c;8eb00:39;8eb3d:30;8eb71:f;8eb84:4;8ec34:c;8ec48:4;8ec74:8;8ec80:2b;8ecaf:26;8ecd9:1;8ecea:44;8ed32:1e;8ed54:45;8ed9d:21;8eebe:1d;8eedf:16;8eef9:1;8ef00:2;8ef08:2;8ef10:2;8ef18:4;8ef21:3;8ef28:4;8ef30:4;8ef38:1;8ef40:2;8ef50:4;8ef58:2;8ef61:1;8ef68:2;8ef70:2;8ef78:2;8ef81:1;8ef88:2;8ef91:1;8ef99:1;8efa1:1;8efa8:2;8efb0:2;8efb8:2;8efc0:2;8efc8:2;8efd0:2;8efd8:2;8efe0:5;8efeb:16;8f005:8;8f011:8;8f01d:8;8f029:8;8f035:6;8f041:8;8f04d:8;8f059:8;8f065:32;8f09b:3f;8f0de:1;8f0e3:92;8f179:36;8f1b3:15;8f1cc:21;8f1f1:7b;8f270:3;8f277:2d;8f2a8:20;8f2d0:11;8f2e5:3;8f2ed:7;8f2fc:4;8f308:13;8f31f:1;8f324:17;8f33f:1;8f344:8;8f354:4;8f360:f;8f373:1;8f378:8;8f388:4;8f394:e;8f3a6:1e;8f3d0:c30")
    };
    static Spec spec(String name) {
        for (Spec spec:SPECS) if (spec.name.equalsIgnoreCase(name)) return spec;
        return null;
    }
    static boolean compatible(String name,byte[] image) throws IOException {
        Spec spec=spec(name);
        if (spec==null || image.length!=spec.size) return false;
        byte[] normalized=image.clone();
        for (int[] range:spec.mutable) Arrays.fill(normalized,range[0],range[0]+range[1],(byte)0);
        return spec.layoutHash.equals(ExecutableCheck.sha256(new ByteArrayInputStream(normalized)));
    }
}
