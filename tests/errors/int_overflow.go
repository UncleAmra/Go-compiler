// ERROR 7: integer literal overflows int
package main

import "fmt"

func main() {
	fmt.Println(9223372036854775808)
}
