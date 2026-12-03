/**
* SPDX-License-Identifier: Apache-2.0
* Licensing notice updated December 3, 2026: Apache-2.0 client SDK scope.
* Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
*
* Licensed under the Apache License, Version 2.0 (the "License");
* you may not use this file except in compliance with the License.
* You may obtain a copy of the License at
*
*     https://www.apache.org/licenses/LICENSE-2.0
*
* Unless required by applicable law or agreed to in writing, software
* distributed under the License is distributed on an "AS IS" BASIS,
* WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
* See the License for the specific language governing permissions and
* limitations under the License.
*
* See LICENSE.md for project scope and LICENSES/Apache-2.0.txt for the text.
*
* Date: Nov 30th, 2026
* Author: Zuo, Ruoyu
*
**/

import com.sun.jna.*;
import com.sun.jna.ptr.*;
import dexrobot.ipc.GcmIpc.SegmentDescriptor;
import dexrobot.ipc.GcmIpc.SlaveLayout;
import java.util.Arrays;

/** Linux 64-bit example: protobuf descriptor + public C ABI through JNA. */
public final class GcmClient {

    public interface Api extends Library {

        int grcm_client_open(PointerByReference client);

        int grcm_client_open_group(PointerByReference client, String group);

        void grcm_client_close(Pointer client);

        int grcm_client_get_descriptor(Pointer client, PointerByReference data, LongByReference size);

        void grcm_client_free(Pointer data);

        int grcm_client_pdo_latest(Pointer client, Frame frame);

        int grcm_client_pdo_write(Pointer client, Output output);

        int grcm_client_sdo_transfer(Pointer client, Request request, Response response, int timeout);
    }

    @Structure.FieldOrder({"sequence", "timestamp", "wkc", "inputLength", "outputLength", "inputs", "outputs"})
    public static class Frame extends Structure {

        public long sequence, timestamp;

        public int wkc;

        public short inputLength, outputLength;

        public byte[] inputs = new byte[1024], outputs = new byte[512];
    }

    @Structure.FieldOrder({"mask", "length", "reserved", "outputs"})
    public static class Output extends Structure {

        public long mask;

        public short length, reserved;

        public byte[] outputs = new byte[512];
    }

    @Structure.FieldOrder({"slave", "index", "subindex", "read", "completeAccess", "reserved", "length", "data"})
    public static class Request extends Structure {

        public short slave, index;

        public byte subindex, read, completeAccess, reserved;

        public short length;

        public byte[] data = new byte[256];
    }

    @Structure.FieldOrder({"sequence", "timestamp", "status", "nativeCode", "slave", "index", "subindex", "read", "length", "data"})
    public static class Response extends Structure {

        public long sequence, timestamp;

        public int status, nativeCode;

        public short slave, index;

        public byte subindex, read;

        public short length;

        public byte[] data = new byte[256];
    }

    static void check(int rc) {
        if (rc != 0) throw new IllegalStateException("GCM result=" + rc + "; reopen after reconnect");
    }

    static byte[] unhex(String text) {
        String s = text.replaceAll("\\s", "");
        if (s.length() % 2 != 0) throw new IllegalArgumentException("Odd hex length");
        byte[] bytes = new byte[s.length()/2];
        for (int i=0;i<bytes.length;i++) bytes[i]=(byte)Integer.parseInt(s.substring(2*i,2*i+2),16);
        return bytes;
    }

    static String hex(byte[] data) {
        StringBuilder text = new StringBuilder();
        for (byte b : data) text.append(String.format("%02X ", b & 255));
        return text.toString().trim();
    }

    public static void main(String[] args) throws Exception {
        if (Native.SIZE_T_SIZE != 8) throw new IllegalStateException("Requires 64-bit Linux");
        String group = null, pdo = null, sdo = null;
        int slave = 1, index = 0x6041, sub = 0;

        for (int i=0;i<args.length;i++) {
            if (i+1 >= args.length) throw new IllegalArgumentException("Missing option value");
            String value=args[++i];

            switch(args[i-1]) {
                case "--group": group=value; break;
                case "--slave": slave=Integer.decode(value); break;
                case "--sdo-index": index=Integer.decode(value); break;
                case "--subindex": sub=Integer.decode(value); break;
                case "--pdo-write": pdo=value; break;
                case "--sdo-write": sdo=value; break;
                default: throw new IllegalArgumentException("Unknown option " + args[i-1]);
            }
        }

        if(slave<1 || slave>64 || index<0 || index>65535 || sub<0 || sub>255)
            throw new IllegalArgumentException("Invalid slave/index/subindex");
        Api api=Native.load("grcm_ipc_client", Api.class);
        PointerByReference handle=new PointerByReference();
        check(group == null ? api.grcm_client_open(handle) : api.grcm_client_open_group(handle,group));
        Pointer client=handle.getValue();

        try {
            PointerByReference data=new PointerByReference();
            LongByReference size=new LongByReference();
            check(api.grcm_client_get_descriptor(client,data,size));
            SegmentDescriptor descriptor;

            try {
                descriptor=SegmentDescriptor.parseFrom(data.getValue().getByteArray(0,Math.toIntExact(size.getValue())));
            }

            finally {
                api.grcm_client_free(data.getValue());
            }

            if(descriptor.getAbiVersion()!=1 || descriptor.getDataLayoutVersion()!=6)
                throw new IllegalStateException("Requires ABI 1 / data layout 6");
            System.out.println(descriptor);
            SlaveLayout selected=null;
            for(SlaveLayout entry:descriptor.getSlavesList()) if(entry.getSlave()==slave) selected=entry;
            if(selected==null) throw new IllegalArgumentException("Slave not in group");
            Frame frame=new Frame();
            long deadline=System.nanoTime()+2_000_000_000L;
            int rc;
            while((rc=api.grcm_client_pdo_latest(client,frame))==7 && System.nanoTime()<deadline) Thread.sleep(10);
            check(rc);
            int in=Short.toUnsignedInt(frame.inputLength), out=Short.toUnsignedInt(frame.outputLength);
            if(in>1024 || out>512 || selected.getInputOffset()+selected.getInputLength()>in)
                throw new IllegalStateException("Invalid frame/slice length");
            System.out.println("PDO sequence="+frame.sequence+" WKC="+frame.wkc+" input="+
                    hex(Arrays.copyOfRange(frame.inputs,selected.getInputOffset(),selected.getInputOffset()+selected.getInputLength())));

            if(pdo!=null) {
                byte[] bytes=unhex(pdo);
                if(bytes.length!=selected.getOutputLength() || selected.getOutputOffset()+bytes.length>out)
                    throw new IllegalArgumentException("Provide exact mapped slave output length");
                Output command=new Output();
                command.mask=1L<<(slave-1); command.length=(short)out;
                System.arraycopy(frame.outputs,0,command.outputs,0,out);
                System.arraycopy(bytes,0,command.outputs,selected.getOutputOffset(),bytes.length);
                check(api.grcm_client_pdo_write(client,command));
                System.out.println("PDO enqueued; verify device feedback");
            }

            Request request=new Request(); Response response=new Response();
            request.slave=(short)slave; request.index=(short)index; request.subindex=(byte)sub;
            request.read=(byte)(sdo==null?1:0);

            if(sdo!=null) {
                byte[] bytes=unhex(sdo);
                if(bytes.length>256) throw new IllegalArgumentException("SDO exceeds 256 bytes");
                request.length=(short)bytes.length;
                System.arraycopy(bytes,0,request.data,0,bytes.length);
            }

            check(api.grcm_client_sdo_transfer(client,request,response,1000));
            int n=Short.toUnsignedInt(response.length);
            if(response.status!=1 || n>256) throw new IllegalStateException("SDO status="+response.status+" native="+response.nativeCode);
            System.out.println("SDO: "+hex(Arrays.copyOf(response.data,n)));
        }

        finally {
            api.grcm_client_close(client);
        }
    }

}
