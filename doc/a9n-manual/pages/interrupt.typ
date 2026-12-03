#import "/components/reference.typ" : operations, notice, term
#import "@preview/cetz:0.5.2"

= Interrupt

== Interrupt Object Model

#term[Interrupt Region]は，IRQ資源を割り当てる権限を表すCapability Objectである．`MAKE_PORT`は論理IRQ番号，論理CPU，Trigger，Polarityを指定してInterrupt Portを作成する．#term[Interrupt Port]は管理レコードの番号を持ち，Notification Portを通知先としてBindする．Native受信資源の対応はHALに閉じ込める．

InitはInterrupt Region CapabilityをRoot Node Slot 8に受け取る．GenericからInterrupt RegionとInterrupt Portを作成する経路は存在しない．IRQ番号の範囲はアーキテクチャごとのABIが定める．

#figure([
  #set text(size: 7.5pt)
  #cetz.canvas({
    import cetz.draw: *

    set-style(
      stroke: 0.45pt,
      mark: (transform-shape: false, fill: black),
    )

    content((-4.8, 1.65), [$n$: IRQ番号], anchor: "west")

    for (position, body, object-name) in (
      ((-4.8, 0), [Interrupt Region], "interrupt-region"),
      ((-1.6, 0), [#align(center)[Interrupt Port \ IRQ $n$]], "interrupt-port"),
      ((1.6, 0), [Notification Port], "notification-port"),
      ((4.8, 0), [Driver Process], "driver-process"),
      ((-1.6, 1.65), [Hardware IRQ], "hardware-irq"),
    ) {
      content(
        position,
        body,
        name: object-name,
        frame: "rect",
        padding: 0.5em,
        fill: luma(247),
      )
    }

    line("interrupt-region.east", "interrupt-port.west", mark: (end: ">"))
    content((-3.2, 0.5), [`MAKE_PORT`], anchor: "south")
    line("interrupt-port.east", "notification-port.west", mark: (end: ">"))
    content((0, 0.5), [`BIND`], anchor: "south")
    line("notification-port.east", "driver-process.west", mark: (end: ">"))
    content((3.2, 0.5), [Wakeup / MR], anchor: "south")
    line("hardware-irq.south", "interrupt-port.north", mark: (end: ">"))
    content((-1.42, 0.88), [HAL / CPU], anchor: "west")
    line(
      "driver-process.south",
      (4.8, -1.45),
      (-1.6, -1.45),
      "interrupt-port.south",
      mark: (end: ">"),
    )
    content((1.6, -1.27), [`ACK` / Resume], anchor: "south")
  })
], caption: [IRQ Capabilityの作成，Binding，配送，ACK])

== Interrupt Region

#operations(
  [`MAKE_PORT = 1`], [`MR2 = logical IRQ` \ `MR3 = logical CPU` \ `MR4 = trigger` \ `MR5 = polarity` \ `MR6 = destination node` \ `MR7 = destination index`], [論理資源と必要なNative受信資源を確保し，初回ACKまで論理配送を閉じてPortを作成する．Destination Nodeは`NODE`，Destination Slotは`NONE`を要求する．], [`PERMISSION_DENIED`，`INVALID_DESCRIPTOR`，`INVALID_ARGUMENT`，`TRY_AGAIN`，`FATAL`．],
)

`MAKE_PORT`にはInterrupt Regionの`WRITE`が必要である．Triggerは`Keep = 0`，`Edge = 1`，`Level = 2`，Polarityは`Keep = 0`，`High = 1`，`Low = 2`である．Keepは属性ごとに独立して既存設定を維持する．不正値や設定不能な指定は拒否する．Onlineな論理CPUを一つ指定し，Port存続中は変更しない．

HALは信頼された資源定義からscopeを取得し，Native受信資源の競合も検査する．`SHARED`はIRQ番号で，`PER_CPU`はIRQ番号と配送CPUで所有権を識別する．共有IRQは配送CPUを変えても重複確保できない．共通KernelはNative VectorやINTIDを保持しない．管理レコード数は`IRQ_PORT_COUNT_MAX`で制限し，論理IRQ番号空間とCPU数の直積を確保しない．使用中・回収待ちの資源や管理レコード不足は`TRY_AGAIN = 7`を返す．

PC99では通常の論理IRQをGSIとし，MSI論理資源を`(1 << 32) + vector`（`0x30..0xef`）としてCPUごとに定義する．Native APIC IDは起動情報の`arch_info[16] = CPU数`，`arch_info[17 + CPU] = APIC ID`から取得する．この固定規約によってUser Platform Driverが受信先を求め，Device DriverがMSI Address / DataとPCI設定を扱う．IOAPIC共有レジスタの操作主体はHALのみである．GICv2 BackendではPPI/SPIのINTIDを論理資源番号とし，入力PolarityはHigh固定とする．

Destination Indexの範囲はNode実装で検査されない．ユーザ空間は，Destination NodeのRadixからIndexの上限を検証する必要がある．

== Interrupt Port

#operations(
  [`BIND_NOTIFICATION_PORT = 1`], [`MR2 = notification port descriptor`], [Notification Port CapabilityをIRQ Handler SlotへCopyする．Handler未Bind状態を要求する．], [`INVALID_DESCRIPTOR`，`ILLEGAL_OPERATION`，`FATAL`．],
  [`UNBIND_NOTIFICATION_PORT = 2`], [追加引数なし．], [論理配送を閉じ，通知先を削除する．IRQ所有権は維持し，再接続後はACKで再開する．], [`FATAL`．],
  [`ACK = 3`], [追加引数なし．], [管理レコードの保留通知を再配送するか，受信を再Enableする．呼出しCPUには依存しない．], [`FATAL`．],
  [`GET_INFO = 4`], [追加引数なし．], [`MR2 = logical IRQ`，`MR3 = logical CPU`，`MR4 = requested trigger`，`MR5 = requested polarity`を返す．Keepも要求値のまま返し，IRQ状態は変更しない．], [`PERMISSION_DENIED`，`FATAL`．],
)

Bind，Unbind，ACKには`WRITE`が，`GET_INFO`には`READ`が必要である．Bind先Notification Portにも`WRITE`が必要である．すべてのPort操作で，権限不足は`PERMISSION_DENIED`，失効済みPortは`ILLEGAL_OPERATION`を返す．`GET_INFO`は旧`GET_IRQ_NUMBER`を置き換えるOperationであり，NotificationへのBind前でも利用できる．管理レコードの番号・可変なIRQ処理状態やDevice固有のMSI形式は公開しない．

Hardware IRQはHALがNative受信処理を行い，論理IRQ番号と実際の受信CPUを共通Dispatcherへ渡す．現x86/GICv2 BackendはMask・EOIを通知前に完了し，同じGiant LockでACKとの競合を防ぐ．ACK待ち中の追加受信は一つの保留状態に集約する．MSI発生源の制御とDevice Event処理はDriverが行う．

#notice(
  [WARNING],
  [Driverが`ACK`を実行しない場合，Portからの論理配送は再開しない．Device StatusをClearする前に`ACK`を実行すると，同じLevel-triggered IRQが再配送され続ける可能性がある．DriverはDevice固有のStatus確認とClearを完了してから`ACK`を実行する必要がある．MSIのDevice側MaskはDriverが管理する．],
)

未所有の受信でもHALはNative側の完了処理を行い，Userへは通知しない．作成，Bind，初回ACK，Device有効化の順に初期化する．MSI DriverはPlatform規約で求めた受信先からMessageを構成する．

== Revoke and Concurrency

Nodeの`REVOKE`と最後のAliasの`REMOVE`は，既存のPortの`revoke()`で処理する．まず論理配送を閉じ，HALの結合解除とNotification参照の削除を試みる．未完了なら`TRY_AGAIN`を返し，資源と再試行用のSlot参照を保持する．解放途中のPortは別AliasからもACKや再Bindで再開できない．完了後に全Aliasを無効化し，管理レコードを解放する．残った無効なSlotはUserがREMOVEする．無効なSlotのCOPY/MOVEによって権限が復活することはない．

Kernelには回収待ちリストやTimer/IPI／割り当て時の自動再試行を置かない．Userが同じREVOKE／REMOVEを後で再試行する．再試行しなければ資源は保持される．親NodeやRegionの回収も未完了を伝播し，回収済みの子孫は元に戻さない．無関係なPortは解放しない．Notificationの付け直しはUserが既存のUnbind/Bind/ACKを使って行う．MAKE_PORTは失敗し得る処理をSlot公開前に完了させ，参照不能な回収待ちレコードを残さない．

旧IRQは通知しない．MSI Driverは事前に発生源を停止・Drainする．現PC99にはその証明を受け取る経路がないため，解放したMSI受信資源は初回ACKの有無によらず再起動まで隔離する．この隔離は再試行では解除されない．

再開成功は必要な操作の適用完了を意味する．PPIなど対象CPUでの操作が必要な場合だけ同期Remote Callを利用する．発行はGiant Lockで直列化し，受信側はLockを取らずNative操作だけを実行する．Giant Lock待ち中も要求を処理するため，保持側が待っても進行できる．要求・完了のrelease/acquireと要求の一度だけの取得によって，遅延IPIによる重複実行を防ぐ．

SMP Buildでは，Interrupt Port OperationとHardware IRQ HandlerがGiant Lock内でIRQ Handler TableとNotification Bindingを更新する．ただし，Interrupt Portの作成，Binding変更，Driver起動をまとめるTransactionは存在しない．Initまたは単一のResource Managerが，Driverを起動する前にこれらのOperationを順序付ける必要がある．
