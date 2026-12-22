package com.jky.camera;

import android.Manifest;
import android.app.Activity;
import android.content.ContentValues;
import android.content.pm.PackageManager;
import android.graphics.Bitmap;
import android.net.Uri;
import android.os.Build;
import android.os.Handler;
import android.provider.MediaStore;
import android.view.PixelCopy;
import android.view.SurfaceView;
import android.widget.Toast;
import java.io.IOException;
import java.io.OutputStream;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.Locale;

final class ScreenshotStore {
    static final int PERMISSION = 41;

    static void capture(Activity activity, SurfaceView surface) {
        if (surface == null || !surface.getHolder().getSurface().isValid()) return;
        if (Build.VERSION.SDK_INT < 29 && activity.checkSelfPermission(Manifest.permission.WRITE_EXTERNAL_STORAGE)
                != PackageManager.PERMISSION_GRANTED) {
            activity.requestPermissions(new String[]{Manifest.permission.WRITE_EXTERNAL_STORAGE}, PERMISSION);
            return;
        }
        Bitmap bitmap = Bitmap.createBitmap(surface.getWidth(), surface.getHeight(), Bitmap.Config.ARGB_8888);
        PixelCopy.request(surface, bitmap, result -> {
            if (result != PixelCopy.SUCCESS) {
                bitmap.recycle();
                Toast.makeText(activity, "请等待画面稳定后再抓拍", Toast.LENGTH_SHORT).show();
                return;
            }
            new Thread(() -> save(activity, bitmap), "camera-screenshot").start();
        }, new Handler(activity.getMainLooper()));
    }

    private static void save(Activity activity, Bitmap bitmap) {
        Uri uri = null;
        String message = "已保存到手机相册";
        try {
            String name = "Camera-" + new SimpleDateFormat("yyyyMMdd-HHmmss", Locale.ROOT).format(new Date()) + ".jpg";
            ContentValues values = new ContentValues();
            values.put(MediaStore.Images.Media.DISPLAY_NAME, name);
            values.put(MediaStore.Images.Media.MIME_TYPE, "image/jpeg");
            if (Build.VERSION.SDK_INT >= 29) {
                values.put(MediaStore.Images.Media.RELATIVE_PATH, "Pictures/RK3576");
                values.put(MediaStore.Images.Media.IS_PENDING, 1);
            }
            uri = activity.getContentResolver().insert(MediaStore.Images.Media.EXTERNAL_CONTENT_URI, values);
            if (uri == null) throw new IOException("无法创建相册文件");
            try (OutputStream output = activity.getContentResolver().openOutputStream(uri)) {
                if (output == null || !bitmap.compress(Bitmap.CompressFormat.JPEG, 95, output))
                    throw new IOException("截图写入失败");
            }
            if (Build.VERSION.SDK_INT >= 29) {
                values.clear(); values.put(MediaStore.Images.Media.IS_PENDING, 0);
                activity.getContentResolver().update(uri, values, null, null);
            }
        } catch (IOException | SecurityException error) {
            if (uri != null) activity.getContentResolver().delete(uri, null, null);
            message = "截图保存失败";
        } finally { bitmap.recycle(); }
        String result = message;
        activity.runOnUiThread(() -> Toast.makeText(activity, result, Toast.LENGTH_LONG).show());
    }
}
