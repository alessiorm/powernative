package dev.nxnative.android;

import android.app.Service;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.os.Bundle;
import android.os.Handler;
import android.os.IBinder;
import android.os.Message;
import android.os.Messenger;
import android.os.ParcelFileDescriptor;
import android.os.RemoteException;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.system.StructPollfd;
import android.util.Log;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.TimeoutException;

/** Hosts one game's streaming decoder in its own address space. The native worker waits for the first request. */
public final class PackDecoderService extends Service {
    private static final String TAG = "nxpack-decoder";
    private boolean running;

    @Override public IBinder onBind(Intent intent) {
        return new Messenger(new Handler(getMainLooper(), this::receive)).getBinder();
    }

    @Override public void onDestroy() {
        super.onDestroy();
        // The pack process may be killed while the guest decoder is still inside a call.
        if (running) android.os.Process.killProcess(android.os.Process.myPid());
    }

    private boolean receive(Message message) {
        Bundle args = message.getData();
        ParcelFileDescriptor socket = args.getParcelable("socket");
        if (socket == null) return true;
        String title = args.getString("title"), modules = args.getString("modules"), log = args.getString("log");
        if (running || title == null || !title.matches("[0-9A-F]{16}") || modules == null || log == null) {
            try { socket.close(); } catch (IOException e) { Log.w(TAG, "decoder socket", e); }
            return true;
        }
        running = true;
        new Thread(() -> {
            try (ParcelFileDescriptor owned = socket) {
                System.loadLibrary("nxpack_decoder");
                serve0(utf8(title), utf8(modules), utf8(log), owned.getFd());
            } catch (IOException | UnsatisfiedLinkError e) {
                Log.e(TAG, "decoder service failed", e);
            } finally {
                new Handler(getMainLooper()).post(() -> running = false);
            }
        }, "nxpack-decoder").start();
        return true;
    }

    private static byte[] utf8(String value) {
        byte[] bytes = value.getBytes(StandardCharsets.UTF_8);
        return Arrays.copyOf(bytes, bytes.length + 1);
    }

    private static native void serve0(byte[] title, byte[] modules, byte[] log, int socket);

    /** The pack thread keeps this endpoint open only while the split runs. */
    static final class Session implements AutoCloseable, ServiceConnection {
        private final Context context;
        private final CompletableFuture<Messenger> connection = new CompletableFuture<>();
        private ParcelFileDescriptor socket;
        private boolean bound;

        private Session(Context context) { this.context = context; }

        static Session open(Context context, String title, File modules, File log) throws IOException {
            Session s = new Session(context);
            ParcelFileDescriptor[] ends = ParcelFileDescriptor.createSocketPair();
            s.socket = ends[0];
            boolean ready = false;
            try (ParcelFileDescriptor peer = ends[1]) {
                s.bound = context.bindService(new Intent(context, PackDecoderService.class), s, Context.BIND_AUTO_CREATE);
                if (!s.bound) throw new IOException("could not bind the Android game decoder");
                Message start = Message.obtain();
                Bundle args = new Bundle();
                args.putString("title", title);
                args.putString("modules", modules.getPath());
                args.putString("log", log.getPath());
                args.putParcelable("socket", peer);
                start.setData(args);
                s.connection.get(10, TimeUnit.SECONDS).send(start);
                ready = true;
                return s;
            } catch (ExecutionException | TimeoutException | RemoteException e) {
                throw new IOException("could not connect to the Android game decoder", e);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
                throw new IOException("interrupted while connecting to the Android game decoder", e);
            } finally {
                if (!ready) s.close();
            }
        }

        int fd() { return socket.getFd(); }

        boolean finished(int waitMillis) throws IOException {
            try {
                StructPollfd poll = new StructPollfd();
                poll.fd = socket.getFileDescriptor();
                poll.events = (short) OsConstants.POLLIN;
                return Os.poll(new StructPollfd[] {poll}, waitMillis) > 0;
            } catch (ErrnoException e) {
                if (e.errno == OsConstants.EINTR) return false;
                throw e.rethrowAsIOException();
            }
        }

        @Override public void onServiceConnected(ComponentName name, IBinder binder) {
            connection.complete(new Messenger(binder));
        }
        @Override public void onServiceDisconnected(ComponentName name) { onNullBinding(name); }
        @Override public void onBindingDied(ComponentName name) { onNullBinding(name); }
        @Override public void onNullBinding(ComponentName name) {
            connection.completeExceptionally(new IOException("Android game decoder disconnected"));
        }

        @Override public void close() {
            // End the request stream and give the peer time to exit before another split binds.
            try {
                Os.shutdown(socket.getFileDescriptor(), OsConstants.SHUT_WR);
                finished(1000);
            } catch (ErrnoException | IOException e) {
                Log.d(TAG, "decoder already disconnected", e);
            }
            try { socket.close(); } catch (IOException e) { Log.w(TAG, "decoder socket", e); }
            if (bound) context.unbindService(this);
        }
    }
}
