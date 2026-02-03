include $(TOPDIR)/rules.mk

PKG_NAME:=ristgw
PKG_VERSION:=0.1.0
PKG_RELEASE:=1

PKG_BUILD_DIR:=$(BUILD_DIR)/$(PKG_NAME)

include $(INCLUDE_DIR)/package.mk

define Package/ristgw
  SECTION:=net
  CATEGORY:=Network
  TITLE:=RTMP/SRT to RIST gateway
  DEPENDS:=+ffmpeg +librist +libpthread +librt
endef

define Package/ristgw/description
  OpenWrt-friendly gateway: RTMP/SRT ingest to RIST with multi-link support.
endef

define Build/Prepare
	mkdir -p $(PKG_BUILD_DIR)
	$(CP) ./src $(PKG_BUILD_DIR)/
endef

define Build/Compile
	$(TARGET_CC) $(TARGET_CFLAGS) -O2 -Wall \
		-I$(STAGING_DIR)/usr/include \
		$(PKG_BUILD_DIR)/src/ristgw_sender.c \
		-o $(PKG_BUILD_DIR)/ristgw_sender \
		-L$(STAGING_DIR)/usr/lib -lrist -lpthread
endef

define Package/ristgw/install
	$(INSTALL_DIR) $(1)/usr/bin
	$(INSTALL_DIR) $(1)/usr/lib/ristgw
	$(INSTALL_DIR) $(1)/etc/init.d
	$(INSTALL_DIR) $(1)/etc/config
	$(INSTALL_DIR) $(1)/etc/hotplug.d/iface

	$(INSTALL_BIN) $(PKG_BUILD_DIR)/ristgw_sender $(1)/usr/bin/ristgw_sender
	$(INSTALL_BIN) ./scripts/ristgw $(1)/usr/bin/ristgw
	$(INSTALL_BIN) ./scripts/ingest_ffmpeg.sh $(1)/usr/lib/ristgw/ingest_ffmpeg.sh
	$(INSTALL_BIN) ./scripts/ingest_ffmpeg_udp.sh $(1)/usr/lib/ristgw/ingest_ffmpeg_udp.sh
	$(INSTALL_BIN) ./scripts/iface_util.sh $(1)/usr/lib/ristgw/iface_util.sh
	$(INSTALL_BIN) ./openwrt/ristgw.init $(1)/etc/init.d/ristgw
	$(INSTALL_CONF) ./openwrt/ristgw.uci $(1)/etc/config/ristgw
	$(INSTALL_BIN) ./openwrt/ristgw.hotplug $(1)/etc/hotplug.d/iface/80-ristgw
endef

$(eval $(call BuildPackage,ristgw))
