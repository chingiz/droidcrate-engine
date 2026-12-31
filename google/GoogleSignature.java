package io.github.chingiz.droidcrate;

import android.content.pm.PackageInfo;
import android.content.pm.Signature;
import android.content.pm.SigningInfo;
import android.os.Build;
import android.util.Base64;
import android.util.Log;
import java.io.ByteArrayInputStream;
import java.security.cert.CertificateFactory;
import java.util.List;

/**
 * Apps that use Google Play services check that Google signed them. microG, the open replacement, has a signature of
 * its own. So Android tells apps Google's for it. The rule is as narrow as LineageOS's: only for these two packages,
 * only if microG's own key signed them, and only Google's one certificate. Installing and updating still go by the
 * real signature.
 *
 * Android's package manager calls this for all that it says about a package, see Patch.java.
 */
public final class GoogleSignature {
    /** CN=Android, O=Google Inc.: what Google Play services are signed with (from microG's manifest, "fake-signature"). */
    private static final Signature GOOGLE = signature(
            "MIIEQzCCAyugAwIBAgIJAMLgh0ZkSjCNMA0GCSqGSIb3DQEBBAUAMHQxCzAJBgNVBAYTAlVTMRMwEQYDVQQIEwpDYWxpZm9ybmlh"
            + "MRYwFAYDVQQHEw1Nb3VudGFpbiBWaWV3MRQwEgYDVQQKEwtHb29nbGUgSW5jLjEQMA4GA1UECxMHQW5kcm9pZDEQMA4GA1UEAxMH"
            + "QW5kcm9pZDAeFw0wODA4MjEyMzEzMzRaFw0zNjAxMDcyMzEzMzRaMHQxCzAJBgNVBAYTAlVTMRMwEQYDVQQIEwpDYWxpZm9ybmlh"
            + "MRYwFAYDVQQHEw1Nb3VudGFpbiBWaWV3MRQwEgYDVQQKEwtHb29nbGUgSW5jLjEQMA4GA1UECxMHQW5kcm9pZDEQMA4GA1UEAxMH"
            + "QW5kcm9pZDCCASAwDQYJKoZIhvcNAQEBBQADggENADCCAQgCggEBAKtWLgDYO6IIrgqWbxJOKdoR8qtW0I9Y4sypEwPpt1TTcvZA"
            + "pxsdyxMJZ2JORland2qSGT2y5b+3JKkedxiLDmpHpDsz2WCbdxgxRczfey5YZnTJ4VZbH0xqWVW/8lGmPav5xVwnIiJS6HXk+BVK"
            + "ZF+JcWjAsb/GEuq/eFdpuzSqeYTcfi6idkyugwfYwXFU1+5fZKUaRKYCwkkFQVfcAs1fXA5V+++FGfvjJ/CxURaSxaBvGdGDhfXE"
            + "28LWuT9ozCl5xw4Yq5OGazvV24mZVSoOO0yZ31j7kYvtwYK6NeADwbSxDdJEqO4k//0zOHKrUiGYXtqw/A0LFFtqoZKFjnkCAQOj"
            + "gdkwgdYwHQYDVR0OBBYEFMd9jMIhF1Ylmn/Tgt9r45jk14alMIGmBgNVHSMEgZ4wgZuAFMd9jMIhF1Ylmn/Tgt9r45jk14aloXik"
            + "djB0MQswCQYDVQQGEwJVUzETMBEGA1UECBMKQ2FsaWZvcm5pYTEWMBQGA1UEBxMNTW91bnRhaW4gVmlldzEUMBIGA1UEChMLR29v"
            + "Z2xlIEluYy4xEDAOBgNVBAsTB0FuZHJvaWQxEDAOBgNVBAMTB0FuZHJvaWSCCQDC4IdGZEowjTAMBgNVHRMEBTADAQH/MA0GCSqG"
            + "SIb3DQEBBAUAA4IBAQBt0lLO74UwLDYKqs6Tm8/yzKkEu116FmH4rkaymUIE0P9KaMftGlMexFlaYjzmB2OxZyl6euNXEsQH8gjw"
            + "yxCUKRJNexBiGcCEyj6z+a1fuHHvkiaai+KL8W1EyNmgjmyy8AW7P+LLlkR+ho5zEHatRbM/YAnqGcFh5iZBqpknHf1SKMXFh4dd"
            + "239FJ1jWYfbMDMy3NS5CTMQ2XFI1MvcyUTdZPErjQfTbQe3aDQsQcafEQPD+nqActifKZ0Np0IS9L9kR/wbNvyz6ENwPiTrjV2KR"
            + "kEjH78ZMcUQXg0L3BYHJ3lc69Vs5Ddf9uUGGMYldX3WfMBEmh/9iFBDAaTCK");
    /** O=NOGAPPS Project, C=DE: what microG's releases are signed with. */
    private static final Signature MICROG = signature(
            "MIIC7TCCAdWgAwIBAgIEJv+gCTANBgkqhkiG9w0BAQsFADAnMQswCQYDVQQGEwJERTEYMBYGA1UEChMPTk9HQVBQUyBQcm9qZWN0"
            + "MB4XDTEyMTAwNjEyMDUzMloXDTM3MDkzMDEyMDUzMlowJzELMAkGA1UEBhMCREUxGDAWBgNVBAoTD05PR0FQUFMgUHJvamVjdDCC"
            + "ASIwDQYJKoZIhvcNAQEBBQADggEPADCCAQoCggEBAJqNKlM2sOqq2JzkR4KMd1OxV0WbeeMhXcliykj1jCzXZQ32fS3XvaCIDGgn"
            + "kfMrNcUE5D53tDw+TlQfhuNagpOlT7RuaxavVNOk7aRY8afIvBt0eYYcpwQzNxgOQAednNzLfgUa2ptsiMnsY1VB4uvwhCUhwwJM"
            + "gm9v1ttv0RfHToWdWvTbBESJZatUabcc5xmTmgbvMFgPUP6/lsR0p9Jlu2P4aoIv97ZD3mt26WahhVPChYQWzzMJ3SQng3S92CtE"
            + "BO9vfxIs7JOFk1H8bl6pR+POudZzdP6XDlk+XNBckF4dJPWlSE9Kre92bkmK32T3zwS93WAq6BN7bupAci0CAwEAAaMhMB8wHQYD"
            + "VR0OBBYEFBELeqnryECyA5n2mkMfTbpqxCpkMA0GCSqGSIb3DQEBCwUAA4IBAQAHwyrYkzSc+GlS+1pJz9ybE/XjyACuzney5+Dp"
            + "yD40BS8UDzV+x+b0tDLcHtVCIYoUg1rNLfLe6n79P9Xo8cNOH7OexqQnxub0F4tgmzaQQKwfiES3ifNpTcZA3gbkSyR6/tEWNxc/"
            + "NvWIYXD6/XSVQEmFjGCWMI/JPBvE3VaF+nofmCpCLyo7NrqoyVAEdM8q+Rw5y+wbyJjRAZTTaKpekfETfsEVCHwxli2Pds0SDSjC"
            + "Sc929McPW6oIxwpyNM5BI74IDO54lHdAGWXP5Te5JO82dH6MrKYt/v3RpiiNyxxP0qqmExp60lTpdCAiz9WX0spcZgzp5B/1N+Wk"
            + "BB43");

    private static Signature signature(String certificate) {
        return new Signature(Base64.decode(certificate, Base64.DEFAULT));
    }

    private static boolean isMicrog(Signature[] signatures) {
        return signatures != null && signatures.length == 1 && MICROG.equals(signatures[0]);
    }

    public static PackageInfo show(PackageInfo info) {
        if (info == null || !("com.google.android.gms".equals(info.packageName) || "com.android.vending".equals(info.packageName))) return info;
        if (isMicrog(info.signatures)) info.signatures = new Signature[] {GOOGLE};
        if (Build.VERSION.SDK_INT >= 28 && info.signingInfo != null && isMicrog(info.signingInfo.getApkContentsSigners())) {
            try {
                info.signingInfo = google();
            } catch (Exception e) {
                Log.e("droidcrate", "can't say that Google signed it", e);
            }
        }
        return info;
    }

    private static SigningInfo google() throws Exception {
        if (Build.VERSION.SDK_INT >= 35) {
            var key = CertificateFactory.getInstance("X.509").generateCertificate(new ByteArrayInputStream(GOOGLE.toByteArray())).getPublicKey();
            return new SigningInfo(SigningInfo.VERSION_SIGNING_BLOCK_V3, List.of(GOOGLE), List.of(key), null);
        }
        // Older versions have no public way to make one
        Class<?> details = Class.forName(Build.VERSION.SDK_INT >= 33 ? "android.content.pm.SigningDetails" : "android.content.pm.PackageParser$SigningDetails");
        Object ofGoogle = details.getConstructor(Signature[].class, int.class).newInstance(new Signature[] {GOOGLE}, 3);
        return SigningInfo.class.getConstructor(details).newInstance(ofGoogle);
    }

    private GoogleSignature() {}
}
