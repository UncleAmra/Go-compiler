// ERROR 7: constant 9223372036854775808 overflows int
package main

import "fmt"

func main() {
	fmt.Println(1 << 63)
}
