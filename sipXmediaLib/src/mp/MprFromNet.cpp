//
// Copyright (C) 2026 SIP Spectrum, Inc.  All rights reserved.
// Licensed to SIPfoundry under a Contributor Agreement.
//
// Copyright (C) 2006-2016 SIPez LLC.  All rights reserved.
//
// Copyright (C) 2004-2008 SIPfoundry Inc.
// Licensed by SIPfoundry under the LGPL license.
//
// Copyright (C) 2004-2006 Pingtel Corp.  All rights reserved.
// Licensed to SIPfoundry under a Contributor Agreement.
//
// $$
///////////////////////////////////////////////////////////////////////////////


#include <rtcp/RtcpConfig.h>

#undef WANT_RTCP_LOG_MESSAGES

// SYSTEM INCLUDES
#include <assert.h>

#ifdef __pingtel_on_posix__
#include <os/OsIntTypes.h>
#include <sys/types.h>
#include <netinet/in.h>
#endif

#ifdef _VXWORKS
#include <inetlib.h>
#endif

// APPLICATION INCLUDES
#include <mp/MprFromNet.h>
#include <mp/MpMisc.h>
#include <mp/MpUdpBuf.h>
#include <mp/MprRtpDispatcher.h>
#ifdef INCLUDE_RTCP /* [ */
#include <rtcp/RTPHeader.h>
#include <rtcp/RTCPHeader.h>
#endif /* INCLUDE_RTCP ] */
#include <os/OsEvent.h>
#include <os/OsMutex.h>
#include <os/OsDefs.h>
#include <mp/MpResourceMsg.h>
#include <mp/MpSetSocketsMsg.h>
#include <mp/NetInTask.h>
#include <mp/MpFlowGraphBase.h>
#include <mp/MpDtlsPacketMsg.h>
#include <mp/MpIntResourceMsg.h>
#include <mp/MpDtls.h>

// EXTERNAL FUNCTIONS
// EXTERNAL VARIABLES
// CONSTANTS
// STATIC VARIABLE INITIALIZATIONS

/* //////////////////////////// PUBLIC //////////////////////////////////// */

/* ============================ CREATORS ================================== */

//#define ENABLE_MULTIPLE_NETINTASKS

MprFromNet::MprFromNet()
: mDiscardCtlMutex(OsMutex::Q_PRIORITY|OsMutex::INVERSION_SAFE)
, mRegistrationSyncMutex(OsMutex::Q_PRIORITY|OsMutex::INVERSION_SAFE)
#ifdef ENABLE_MULTIPLE_NETINTASKS
, mNetInTask(NetInTask::createNetInTask())
#else
, mNetInTask(NetInTask::getNetInTask())
#endif
, mRegistered(FALSE)
, mpRtpDispatcher(NULL)
, mDiscardSelectedStream(FALSE)
, mDiscardedSSRC(0)
, mpFlowGraph(NULL)
, mRtcpMux(FALSE)
, mpDtls(NULL)
, mpDtlsRtcp(NULL)
#ifdef INCLUDE_RTCP /* [ */
, mpiRTCPDispatch(NULL)
, mpiRTPDispatch(NULL)
#else /* INCLUDE_RTCP ] [ */
, mRtcpCount(0)
#endif /* INCLUDE_RTCP ] */
, mNumPushed(0)
, mNumPktsRtcp(0)
, mNumPktsRtp(0)
, mNumEncDropped(0)
, mNumLoopDropped(0)
{
#ifndef INCLUDE_RTCP /* [ */
   mInRtpHandle  = StartRtpSession(NULL, RTP_DIR_IN, (char) -1);
#endif /* INCLUDE_RTCP ] */
}

MprFromNet::~MprFromNet()
{
   resetSockets();

#ifdef INCLUDE_RTCP /* [ */
// Release the references held to the RTP and RTCP Dispatchers used for
// routing packets to the RTCP component
   if(mpiRTPDispatch)
   {
      mpiRTPDispatch->Release(ADD_RELEASE_CALL_ARGS(__LINE__));
      mpiRTPDispatch = NULL;
   }

   if(mpiRTCPDispatch)
   {
      mpiRTCPDispatch->Release(ADD_RELEASE_CALL_ARGS(__LINE__));
      mpiRTCPDispatch = NULL;
   }
#else /* INCLUDE_RTCP ] [ */
   if (NULL != mInRtpHandle)
      FinishRtpSession(mInRtpHandle);
   mInRtpHandle  = NULL;
#endif /* INCLUDE_RTCP ] */

#ifdef ENABLE_MULTIPLE_NETINTASKS
   mNetInTask->destroy();
#endif
}

/* ============================ MANIPULATORS ============================== */

OsStatus MprFromNet::setSockets(const UtlString& resourceName,
                                OsMsgQ& flowgraphQueue,
                                OsSocket* rtpSocket,
                                OsSocket* rtcpSocket)
{
    MpSetSocketsMsg message(resourceName, rtpSocket, rtcpSocket);

    return(flowgraphQueue.send(message, OsTime::OS_INFINITY /*sOperationQueueTimeout*/));
}

OsStatus MprFromNet::setSockets(OsSocket& rRtpSocket, OsSocket& rRtcpSocket)
{
   OsStatus res;
   OsEvent notify;

   // We should release mutex before blocking on notify event to avoid deadlock.
   {
      OsLock lock(mRegistrationSyncMutex);

      resetSocketsInternal();
      res = mNetInTask->addNetInputSources(&rRtpSocket, &rRtcpSocket, this, &notify);
      assert(res == OS_SUCCESS);

      mRegistered = TRUE;
   }
   notify.wait();

   return OS_SUCCESS;
}

OsStatus MprFromNet::resetSockets(const UtlString& resourceName, OsMsgQ& flowgraphMessageQueue)
{
   MpResourceMsg message(MpResourceMsg::MPRM_RESET_SOCKETS, resourceName);

   return(flowgraphMessageQueue.send(message, OsTime::OS_INFINITY /*sOperationQueueTimeout*/));
}

OsStatus MprFromNet::resetSockets()
{
   UtlBoolean needWait;
   OsEvent notify;

   // We should release mutex before blocking on notify event to avoid deadlock.
   {
      OsLock lock(mRegistrationSyncMutex);
      needWait = resetSocketsInternal(&notify);
   }

   if (needWait)
   {
      notify.wait();
   }

   return OS_SUCCESS;
}

UtlBoolean MprFromNet::handleMessage(MpResourceMsg& rMsg)
{
   UtlBoolean handled = FALSE;

   switch (rMsg.getMsg())
   {
       case MpResourceMsg::MPRM_SET_SOCKETS:
       {
           MpSetSocketsMsg* pMsg = (MpSetSocketsMsg*)&rMsg;
           OsSocket* rtpSocket = pMsg->getRtpSocket();
           OsSocket* rtcpSocket = pMsg->getRtcpSocket();
           assert(rtpSocket);
           assert(rtcpSocket);
           setSockets(*rtpSocket, *rtcpSocket);
           handled = TRUE;
       }
       break;

       case MpResourceMsg::MPRM_DTLS_PACKET:
       {
          MpDtlsPacketMsg* pMsg = (MpDtlsPacketMsg*)&rMsg;
          MpDtls* pDtls = pMsg->isFromRtcpTransport() ? mpDtlsRtcp : mpDtls;
          if (pDtls != NULL)
          {
             const UtlString& packet = pMsg->getPacket();
             pDtls->processIncomingPacket(packet.data(), packet.length());
          }
          handled = TRUE;
       }
       break;

       // The retransmit and hard-timeout timers belong to one association, so
       // the engine posts its transport as the message data (see
       // MpDtls::postTimerMessage).  Driving the wrong engine here would stall
       // one handshake while spuriously re-arming the other.
       case MpResourceMsg::MPRM_DTLS_RETRANSMIT:
       {
          MpDtls* pDtls = dtlsEngineForTimerMsg(rMsg);
          if (pDtls != NULL)
          {
             pDtls->handleRetransmit();
          }
          handled = TRUE;
       }
       break;

       case MpResourceMsg::MPRM_DTLS_HANDSHAKE_TIMEOUT:
       {
          MpDtls* pDtls = dtlsEngineForTimerMsg(rMsg);
          if (pDtls != NULL)
          {
             pDtls->handleHandshakeTimeout();
          }
          handled = TRUE;
       }
       break;

       default:
           OsSysLog::add(FAC_MP, PRI_ERR, "MprFromNet::handleMessage unhandled message type: %d",
               rMsg.getMsg());
           OsSysLog::flush();
           assert(0);
   }

   return(handled);
}

MpDtls* MprFromNet::dtlsEngineForTimerMsg(const MpResourceMsg& rMsg) const
{
   // MpDtls posts its transport as the int payload; anything else came from
   // an older sender and is assumed to be the RTP association.
   const MpIntResourceMsg* pMsg =
      dynamic_cast<const MpIntResourceMsg*>(&rMsg);
   if (pMsg != NULL && pMsg->getData() == MpDtls::DTLS_TRANSPORT_RTCP)
   {
      return mpDtlsRtcp;
   }
   return mpDtls;
}

UtlBoolean MprFromNet::setSrtpParams(SdpMediaLine::SdpCryptoSuiteType cryptoSuite,
                                    const UtlString& cryptoKey,
                                    MpSrtpKeyUse keyUse)
{
   UtlBoolean ok = TRUE;

   if (keyUse != MP_SRTP_KEY_USE_RTCP_ONLY)
   {
      ok = mSrtp.setSrtpParams(cryptoSuite, cryptoKey, TRUE /* forUnprotect? */) && ok;
   }
   if (keyUse != MP_SRTP_KEY_USE_RTP_ONLY)
   {
      ok = mSrtcp.setSrtpParams(cryptoSuite, cryptoKey, TRUE /* forUnprotect? */) && ok;
   }

   OsSysLog::add(FAC_MP, PRI_DEBUG,
      "MprFromNet::setSrtpParams: installed inbound keys for %s, cryptoSuite=%d, ok=%d",
      MpSrtpKeyUseString(keyUse), cryptoSuite, ok);

   return ok;
}

OsStatus MprFromNet::setRtcpMux(const UtlString& resourceName,
                               OsMsgQ& flowgraphMessageQueue,
                               UtlBoolean enabled)
{
   MpIntResourceMsg message(MpResourceMsg::MPRM_SET_RTCP_MUX, resourceName,
                            enabled ? 1 : 0);
   return flowgraphMessageQueue.send(message, OsTime::OS_INFINITY);
}

void MprFromNet::setRtcpMux(UtlBoolean enabled)
{
   mRtcpMux = enabled;

   OsSysLog::add(FAC_MP, PRI_INFO,
      "MprFromNet::setRtcpMux: RTP/RTCP multiplexing %s",
      enabled ? "enabled" : "disabled");
}

void MprFromNet::setDtls(MpDtls* pDtls, const UtlString& resourceName,
                         UtlBoolean forRtcpTransport)
{
   if (forRtcpTransport)
   {
      mpDtlsRtcp = pDtls;
   }
   else
   {
      mpDtls = pDtls;
   }
   mDtlsResourceName = resourceName;
}

#ifndef INCLUDE_RTCP /* [ */
OsStatus MprFromNet::getRtcpStats(MprRtcpStats& stats)
{
   stats.ssrc = mInRtpHandle->ssrc;
   stats.seqNumCycles = mInRtpHandle->cycles;
   stats.highSeqNum = mInRtpHandle->seq;
   return OS_SUCCESS;
}

OsStatus MprFromNet::rtcpStats(struct RtpHeader* rtpH)
{
   if (mInRtpHandle->ssrc != rtpH->ssrc)
   {
       const char* name =
#ifdef INCLUDE_RTCP /* [ */
           getName();
#else
           "";
#endif /* INCLUDE_RTCP ] */

      static int firstfew = 0;

      if (firstfew++ < 20)
      {
         if (OsSysLog::willLog(FAC_MP, PRI_DEBUG))
            osPrintf("%s: New SSRC (0x%08X) detected\n", name, rtpH->ssrc);
      }
      mInRtpHandle->ssrc = rtpH->ssrc;
      mInRtpHandle->seq = rtpH->seq - 1;
      mInRtpHandle->cycles = 0;
      mRtcpCount = 0;
   }
   if (mInRtpHandle->seq < rtpH->seq)
   {
      mInRtpHandle->seq = rtpH->seq;
   }
   else
   {
      if ((mInRtpHandle->seq > 0xc000) && (rtpH->seq < 0x4000))
      {
         mInRtpHandle->cycles++;
      }
   }
   return OS_SUCCESS;
}
#endif /* INCLUDE_RTCP ] */

OsStatus MprFromNet::pushPacket(const MpUdpBufPtr &udpBuf, bool isRtcp)
{
   OsLock lock(mDiscardCtlMutex);
   MpRtpBufPtr rtpBuf;
   OsStatus ret = OS_SUCCESS;

#ifdef INCLUDE_RTCP /* [ */
   CRTPHeader   oRTPHeader;
#endif /* INCLUDE_RTCP ] */

   mNumPushed++;

   const char* packetData = udpBuf->getDataPtr();
   int packetSize = udpBuf->getPacketSize();

   // With rtcp-mux (RFC 5761) both kinds of packet arrive on the RTP socket,
   // so which socket delivered this one says nothing about what it is.
   // Classify by packet type instead: section 4 guarantees RTP payload types
   // never collide with the RTCP packet types 192-223, which is why sipXtapi's
   // dynamic payload IDs start at 96 (SdpCodec::SDP_CODEC_MAXIMUM_STATIC_CODEC
   // + 1) and stay clear of the 64-95 range that would alias.
   //
   // Only the RTP/RTCP first-byte range is reclassified; STUN and DTLS records
   // are left alone so the demux below still sees them.  SRTCP leaves both of
   // these header bytes in the clear, so this works protected or not.
   if (mRtcpMux && packetSize >= 2)
   {
      unsigned char b0 = (unsigned char)packetData[0];
      if (b0 >= 128 && b0 <= 191)
      {
         isRtcp = MpSrtp::isRtcpPacket((const uint8_t*)packetData,
                                       (size_t)packetSize) ? true : false;
      }
   }
   // Without rtcp-mux, RTCP has no business on the RTP socket, but some peers
   // send it there anyway.  Drop it, whether or not the session is keyed: read
   // as RTP, its SSRC would be arbitrary report bytes, and the RTP dispatcher
   // could lock onto that and discard the real stream's packets for a while.
   // It isn't handled as RTCP either, since the peer never agreed to the payload
   // type restrictions that make telling the two apart reliable.
   //
   // Debug rather than warning: a peer that does this does it for the whole call
   // (eg: NetSapiens SIPREC, which forwards a WebRTC phone's RTCP this way).
   else if (!mRtcpMux && !isRtcp &&
            MpSrtp::isRtcpPacket((const uint8_t*)packetData, (size_t)packetSize))
   {
      OsSysLog::add(FAC_MP, PRI_DEBUG,
         "MprFromNet::pushPacket: RTCP packet (type=%d) of size %d on the RTP "
         "transport without rtcp-mux, dropping",
         (int)(unsigned char)packetData[1], packetSize);
      return OS_SUCCESS;
   }

   // Pick the DTLS engine and the unprotect context belonging to the socket
   // this packet arrived on, and never cross them.  Both are per transport:
   // without rtcp-mux, RFC 5764 section 3 requires a separate DTLS association
   // for each source and destination port pair, so the RTP and RTCP sockets run
   // their own handshakes and end up with unrelated master keys.  SDES derives a
   // single master key for the whole media line, but RTP and RTCP still get
   // their own contexts from it, since RFC 3711 derives their session keys with
   // different labels.
   //
   // Either can legitimately be absent.  pDtls is NULL on an SDES or plain RTP
   // session, and on the RTCP transport when rtcp-mux collapsed the two
   // associations into one.  rSrtp is unkeyed until a key arrives.
   MpDtls* pDtls = isRtcp ? mpDtlsRtcp : mpDtls;
   MpSrtp& rSrtp = isRtcp ? mSrtcp     : mSrtp;

   // RFC 7983 demultiplex.  This runs for every connection, whatever keying was
   // negotiated: what a packet IS does not depend on how the session was keyed,
   // and a media socket can see DTLS records, STUN and RTP/RTCP either way.
   // Gating the classification itself on an engine being present is what
   // previously let a peer's stray DTLS handshake fall through to
   // CRTCPHeader::VetPacket, which reported the record as a malformed RTCP
   // packet once per retransmission.
   //
   // Runs on the NetInTask thread; DTLS records are ferried to the media thread
   // via MpDtlsPacketMsg, where MpDtls processes them.
   if (packetSize > 0)
   {
      unsigned char firstByte = (unsigned char)packetData[0];

      if (firstByte >= 20 && firstByte <= 63)
      {
         // DTLS record.
         if (pDtls == NULL)
         {
            // Nothing on this transport can service it.  Reached when rtcp-mux
            // is negotiated: there is deliberately no RTCP engine, because RFC
            // 5764 section 3 wants one association per distinct port pair and
            // muxing leaves exactly one.  A peer that offered both a=rtcp: and
            // a=rtcp-mux (legal, RFC 5761 section 5.1.3 -- the a=rtcp: is the
            // fallback for an answerer that will not mux) may still open a
            // handshake on the RTCP port it offered.  Answering it would mean
            // running a second association the negotiation ruled out, so drop
            // and let the peer's handshake time out.
            OsSysLog::add(FAC_MP, PRI_DEBUG,
               "MprFromNet::pushPacket: DTLS record of size %d on the %s transport, "
               "which has no DTLS association - dropping",
               packetSize, isRtcp ? "RTCP" : "RTP");
            return OS_SUCCESS;
         }

         // Post to media thread for MpDtls processing, tagged with the
         // transport it arrived on so it reaches the right engine.
         // Do not fall through to the SRTP unprotect path.
         ret = OS_FAILED;
         if (mpFlowGraph != NULL && !mDtlsResourceName.isNull())
         {
            MpDtlsPacketMsg msg(mDtlsResourceName, packetData, packetSize,
                                isRtcp ? TRUE : FALSE);
            ret = mpFlowGraph->getMsgQ()->send(msg, OsTime::OS_INFINITY);
         }
         if (ret != OS_SUCCESS)
         {
            OsSysLog::add(FAC_MP, PRI_WARNING, "MprFromNet::pushPacket: post DTLS packet failed (%d), dropping", ret);
         }
         return ret;
      }
      else if (firstByte <= 3)
      {
         // STUN - should have been picked off by OsNatDatagramSocket - drop
         return OS_SUCCESS;
      }
      else if (firstByte >= 128 && firstByte <= 191)
      {
         // RTP or RTCP: the ordinary media path for every session, keyed or
         // not.  Falls through to srtpUnprotectIfNeeded() below, which is a
         // no-op on an unkeyed session and decrypts on an SDES or DTLS-SRTP one.
         //
         // The single exception is a transport whose keys come from DTLS whose
         // handshake has not finished, or has finished but whose keys have not
         // yet arrived via MpSetSrtpParamsMsg.  Nothing can authenticate the
         // packet in that window, so drop it rather than hand ciphertext to the
         // RTP parser.  SDES and plain RTP have no handshake to wait on and so
         // never take this branch -- pDtls is NULL for them.
         if (pDtls != NULL && (!pDtls->isActive() || !rSrtp.isSessionCreated()))
         {
            OsSysLog::add(FAC_MP, PRI_DEBUG,
               "MprFromNet::pushPacket: %s packet of size %d dropped while waiting "
               "for the DTLS-SRTP handshake to finish",
               isRtcp ? "RTCP" : "RTP", packetSize);
            return OS_INVALID;
         }
         // fall through
      }
      else
      {
         // Unrecognized first byte - drop.  RTP and RTCP both carry version 2
         // in the top two bits, so nothing outside 128-191 can be either.
         //
         // Warning rather than error for the same reason as the unprotect
         // failures in MpSrtp: this is inbound traffic being rejected, which is
         // the demux doing its job, and anything that can reach the media port
         // can provoke it.
         OsSysLog::add(FAC_MP, PRI_WARNING,
            "MprFromNet::pushPacket: Unrecognized first byte (0x%02x) on the %s transport, dropping",
            firstByte, isRtcp ? "RTCP" : "RTP");
         return OS_INVALID;
      }
   }

   // Note: Will NoOp and return OS_SUCCESS if ENABLE_SRTP is not defined, or if SRTP isn't used
   if (!rSrtp.srtpUnprotectIfNeeded((const uint8_t*)packetData, &packetSize, isRtcp))
   {
      return OS_INVALID;
   }

   // WARNING: do not use udpBuf->getPacketSize() after this point.
   // Size may have changed after SRTP unprotection use packetSize variable instead.

   if (isRtcp == false)
   {
      mNumPktsRtp++;

      // Use more general parse function that takes data pointer and size, since size may have changed after SRTP unprotection
      //rtpBuf = parseRtpPacket(udpBuf);
      rtpBuf = parseRtpPacket(packetData, packetSize, udpBuf->getIP(), udpBuf->getUdpPort());
      if (!rtpBuf.isValid()) 
      {
         return OS_INVALID;
      }

      // Label buf so we know which flowgraph it is used in
      rtpBuf.setFlowGraph(mpFlowGraph);

      // Discard requested RTP stream
      if (mDiscardSelectedStream && rtpBuf->getRtpSSRC() == mDiscardedSSRC)
      {
         return ret;
      }

#ifndef INCLUDE_RTCP /* [ */
      rtcpStats(&rtpBuf->getRtpHeader());
#endif /* INCLUDE_RTCP ] */

      // Send the RTP packet to the RTP dispatcher
      ret = mpRtpDispatcher->pushPacket(rtpBuf);

#ifdef INCLUDE_RTCP /* [ */
      // This is the logic that forwards RTP packets to the RTCP subsystem
      // for Receiver Report calculations.


/**************************************************************************
 *
 *  This is broken.  Not really sure what it should be doing, but this is
 *   doing some calculation based on (1) 8000 Hz sample rate, and (2) the
 *   StrongARM crystal counter.
 *  Worse, the getTimecode() method will always return 0 (I believe).
 *
 *************************************************************************/

      // Set RTP Header Received Timestamp
      {
         unsigned long t = (unsigned long)udpBuf->getTimecode();
         double x;
         x = ((((double) t) * 8000.) / 3686400.);
         t = (unsigned long) x;
         oRTPHeader.SetRecvTimestamp(t);
      }

      // Parse the packet stream into an RTP header
      oRTPHeader.ParseRTPHeader((unsigned char *)packetData);

      // Dispatch packet to RTCP Render object
      if(mpiRTPDispatch)
      {
         mpiRTPDispatch->ForwardRTPHeader((IRTPHeader *)&oRTPHeader);
      }
#endif /* INCLUDE_RTCP ] */

   }
#ifdef INCLUDE_RTCP /* [ */
   else
   {  // RTCP packet
      // Counted here rather than on arrival: by this point the packet has been
      // classified as RTCP, survived any DTLS gating, and been unprotected, so
      // the count means "RTCP we accepted" rather than "datagrams that showed
      // up".  That is what makes it useful for answering whether the peer's
      // RTCP is actually getting through -- particularly with rtcp-mux, where
      // it arrives on the RTP socket and is told apart by packet type.
      mNumPktsRtcp++;

      // Dispatch the RTCP data packet to the RTCP Source object registered
      if(mpiRTCPDispatch)
      {
         int nBytes = CRTCPHeader::VetPacket((unsigned char*)packetData, packetSize, udpBuf->getMaximumPacketSize());
         if (nBytes > 0) 
         {
            mpiRTCPDispatch->ProcessPacket((unsigned char*)packetData, nBytes);
         }
      }
   }
#endif /* INCLUDE_RTCP ] */

   return ret;
}

OsStatus MprFromNet::enableSsrcDiscard(UtlBoolean enable, RtpSRC ssrc)
{
   OsLock lock(mDiscardCtlMutex);
   mDiscardSelectedStream = enable;
   mDiscardedSSRC = ssrc;
 
   return OS_SUCCESS;
}

OsStatus MprFromNet::setRtpDispatcher(MprRtpDispatcher *pRtpDispatcher)
{
   mpRtpDispatcher = pRtpDispatcher;
   assert(mpRtpDispatcher != NULL);

   return OS_SUCCESS;
}

#ifdef INCLUDE_RTCP /* [ */
void  MprFromNet::setDispatchers(IRTPDispatch *piRTPDispatch, INetDispatch *piRTCPDispatch)
{
    IRTPDispatch *pOldRTPDispatch = mpiRTPDispatch;
    INetDispatch *pOldRTCPDispatch = mpiRTCPDispatch;

    // Add our references to the objects
    if (piRTPDispatch) piRTPDispatch->AddRef(ADD_RELEASE_CALL_ARGS(__LINE__));
    if (piRTPDispatch) piRTCPDispatch->AddRef(ADD_RELEASE_CALL_ARGS(__LINE__));

#define RTCP_DEBUG
#ifdef RTCP_DEBUG /* [ */
    {
        int rc1 = -1, rc2 = -1;
        if (piRTPDispatch) {
            piRTPDispatch->AddRef(ADD_RELEASE_CALL_ARGS(__LINE__));
            rc1 = piRTPDispatch->Release(ADD_RELEASE_CALL_ARGS(__LINE__));
        }
        if (piRTPDispatch) {
            piRTCPDispatch->AddRef(ADD_RELEASE_CALL_ARGS(__LINE__));
            rc2 = piRTCPDispatch->Release(ADD_RELEASE_CALL_ARGS(__LINE__));
        }
        OsSysLog::add(FAC_MP, PRI_DEBUG, "MprFromNet::setDispatchers: this=%p, mpiRTPDispatch=%p, mpiRTCPDispatch=%p, piRTPDispatch=%p, piRTCPDispatch=%p, rfs: %d, %d", this, mpiRTPDispatch, mpiRTCPDispatch, piRTPDispatch, piRTCPDispatch, rc1, rc2);
    }
#endif /* RTCP_DEBUG ] */

// Set the dispatch pointers for both RTP and RTCP
    mpiRTPDispatch   = piRTPDispatch;
    mpiRTCPDispatch  = piRTCPDispatch;

    // release old references if the member values were not NULL
    if(pOldRTPDispatch)
    {
        OsSysLog::add(FAC_MP, PRI_DEBUG, "MprFromNet::setDispatchers: freeing pOldRTPDispatch = %p", pOldRTPDispatch);
        pOldRTPDispatch->Release(ADD_RELEASE_CALL_ARGS(__LINE__));
    }

    // Release RTCP Render object
    if(pOldRTCPDispatch)
    {
        OsSysLog::add(FAC_MP, PRI_DEBUG, "MprFromNet::setDispatchers: freeing pOldRTCPDispatch = %p", pOldRTCPDispatch);
        pOldRTCPDispatch->Release(ADD_RELEASE_CALL_ARGS(__LINE__));
    }
}

#endif /* INCLUDE_RTCP ] */


/* ============================ ACCESSORS ================================= */

OsStatus MprFromNet::setFlowGraph(MpFlowGraphBase* flowgraph)
{
    mpFlowGraph = flowgraph;

    return(OS_SUCCESS);
}

/* ============================ INQUIRY =================================== */

/* //////////////////////////// PROTECTED ///////////////////////////////// */

MpRtpBufPtr MprFromNet::parseRtpPacket(const MpUdpBufPtr &buf)
{
   return parseRtpPacket(buf->getDataPtr(), buf->getPacketSize(), buf->getIP(), buf->getUdpPort());
}

MpRtpBufPtr MprFromNet::parseRtpPacket(const char* packetData, int packetLength, const in_addr& ip, int udpPort)
{
   MpRtpBufPtr rtpBuf;
   int offset;
   int csrcSize;
   int csrcCount;

   if (packetLength < (int)sizeof(RtpHeader)) {
      // INVALID: shorter than an RTP packet header.
      OsSysLog::add(FAC_MP, PRI_WARNING, "MprFromNet::parseRtpPacket: packet too short (%d)", packetLength);
      return rtpBuf; // contained pointer is still NULL
   }

   // Get new RTP buffer
   rtpBuf = MpMisc.RtpPool->getBuffer();

   // The header and the payload come from separate pools (RtpHeadersPool and
   // RtpPool), so a valid header can still be missing its payload buffer.  If
   // either pool is empty (MpBufPool::getBuffer has already logged it), drop
   // the packet rather than dereference a NULL buffer below.
   if (!rtpBuf.isValid() || !rtpBuf->getData().isValid()) {
      rtpBuf.release();
      return rtpBuf; // contained pointer is NULL - caller drops the packet
   }

   // Copy source IP and port
   rtpBuf->setIP(ip);
   rtpBuf->setUdpPort(udpPort);

   // Copy RTP header data to RTP buffer.
   memcpy(&rtpBuf->getRtpHeader(), packetData, sizeof(RtpHeader));
   offset = sizeof(RtpHeader);

   if (2 != rtpBuf->getRtpVersion()) {
      // INVALID: we have only heard of version 2.
      //
      // Unreachable from pushPacket(), whose demux only lets a first byte of
      // 128-191 through, and that range IS version 2 in the top two bits.  Kept
      // because parseRtpPacket() is also public API and cannot assume its caller
      // screened the packet.
      OsSysLog::add(FAC_MP, PRI_WARNING, "MprFromNet::parseRtpPacket: RTP version is not 2 (%d)", rtpBuf->getRtpVersion());
      rtpBuf.release();
      return rtpBuf;
   }

   // Adjust packet size according to padding
   if (rtpBuf->isRtpPadding()) {
      uint8_t padBytes = *(packetData + packetLength - 1);

      if ((padBytes > 3) || (padBytes == 0)) {
         // INVALID: padding count is greater than 3.
         OsSysLog::add(FAC_MP, PRI_WARNING, "MprFromNet::parseRtpPacket: improper RTP padding (%d)", padBytes);
         rtpBuf.release();
         return rtpBuf;
      }

      packetLength -= padBytes;
      rtpBuf->disableRtpPadding();
   }

   // Copy CSRC list to RTP buffer
   csrcCount = rtpBuf->getRtpCSRCCount();
   csrcSize = csrcCount * sizeof(RtpSRC);
   if ((offset + csrcSize) > packetLength) {
      // INVALID: CSRC count indicates more CSRCs than remaining packet data
      OsSysLog::add(FAC_MP, PRI_WARNING, "MprFromNet::parseRtpPacket: packet too short (%d) for CSRC count (%d)", packetLength, csrcCount);
      rtpBuf.release();
      return rtpBuf;
   }

   // Note the parentheses: offset is a byte count, so it must be added to the
   // byte pointer *before* the cast to RtpSRC*.  Casting first would scale
   // offset by sizeof(RtpSRC) and read from the wrong (out-of-bounds) location.
   RtpSRC* pCSRCsrc = (RtpSRC*)(packetData + offset);
   RtpSRC* pCSRCdst = rtpBuf->getRtpCSRCs();
   int i;
   for (i=0; i<csrcCount; i++) {
      RtpSRC temp = *pCSRCsrc++;
      *pCSRCdst++ = ntohl(temp);  // use temp to avoid side effects if ntohl is a macro.
   }
   offset += csrcSize;

   // Check for RTP Header extension
   if (rtpBuf->isRtpExtension()) {
      int xLen;     // number of 32-bit words after extension header
      short* pXhdr; // pointer to extension header, after CSRC list

      // Length (in 32bit words) is beared in the second 16bits of first
      // 32bit word of extension header.
      pXhdr = (short*)(packetData + offset);
      xLen = ntohs(pXhdr[1]);

      // Increment offset by extension header plus extension size
      offset += (sizeof(uint32_t) * (1 + xLen));
      if (offset > packetLength) {
         // INVALID: we have moved beyond the end of data before reaching payload
         OsSysLog::add(FAC_MP, PRI_WARNING, "MprFromNet::parseRtpPacket: packet too short (%d) CSRC count=%d, extLen=%d", packetLength, csrcCount, (int)(sizeof(uint32_t) * (1 + xLen)));
         rtpBuf.release();
         return rtpBuf;
      }

   }

   if (!rtpBuf->setPayloadSize(packetLength - offset)) {
      OsSysLog::add(FAC_MP, PRI_WARNING, "MprFromNet::parseRtpPacket: RTP buffer size is too small: %d (need %d)\n", rtpBuf->getPayloadSize(), packetLength - offset);
      rtpBuf.release();
      return rtpBuf;
   }

   // Copy payload to RTP buffer.
   memcpy(rtpBuf->getDataWritePtr(), packetData + offset, rtpBuf->getPayloadSize());

   return rtpBuf;
}

UtlBoolean MprFromNet::resetSocketsInternal(OsEvent *pEvent)
{
   if (!mRegistered)
   {
      return FALSE;
   }

   // What this connection actually took off the wire, logged once at teardown.
   // mNumPushed counts datagrams handed over by NetInTask; the RTP and RTCP
   // counts are incremented only after a packet has survived the demux and been
   // unprotected, so comparing them says whether packets were lost before or
   // after that point without needing per-packet logging.
   OsSysLog::add(FAC_MP, PRI_DEBUG,
      "MprFromNet::resetSockets(%p): datagrams=%d, accepted RTP=%d, accepted RTCP=%d, "
      "dropped(noKey)=%d, dropped(loopback)=%d",
      this, mNumPushed, mNumPktsRtp, mNumPktsRtcp, mNumEncDropped, mNumLoopDropped);

   OsStatus res;

   mRegistered = FALSE;
   res = mNetInTask->removeNetInputSources(this, pEvent);
   if (res == OS_SUCCESS)
   {
      return TRUE;
   }
   else
   {
      assert(FALSE);
      return FALSE;
   }
}

/* //////////////////////////// PRIVATE /////////////////////////////////// */

/* ============================ FUNCTIONS ================================= */
