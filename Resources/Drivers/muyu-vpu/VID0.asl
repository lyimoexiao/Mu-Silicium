Device (VID0)
{
    Name (_HID, "QCOM0733")
    Name (_CID, "UKEV0001")
    Name (_UID, Zero)
    Name (_CCA, One)
    Name (_STA, Zero)
    Name (_CRS, ResourceTemplate ()
    {
        Memory32Fixed (ReadWrite, 0x0AA00000, 0x000F0000)
        Memory32Fixed (ReadWrite, 0x0AAF0000, 0x00010000)
        Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 0xCE }
    })
}
